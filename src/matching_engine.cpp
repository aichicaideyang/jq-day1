#include "jq/matching_engine.hpp"
#include "jq/snapshot.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace jq {
namespace {

std::string describe(OrderId buy, OrderId sell, Price price, Qty qty) {
    return "buy=" + std::to_string(buy) + " sell=" + std::to_string(sell) +
           " price_raw=" + std::to_string(price) + " qty=" + std::to_string(qty);
}

std::string describe(const Fill& f) {
    return describe(f.buy_id, f.sell_id, f.price, f.qty) +
           " (incoming ApplSeqNum=" + std::to_string(f.incoming_id) +
           " clockAtArrival=" + std::to_string(f.incoming_caa) + ")";
}

bool crosses(const Order& order, Price resting_price) {
    return order.Side == Side::Buy ? resting_price <= order.Price : resting_price >= order.Price;
}

bool can_fill_entire_order(const Order& order, const auto& opposite) {
    Qty remaining = order.OrderQty;
    for (const auto& [price, level] : opposite.levels()) {
        if (!crosses(order, price)) break;
        if (level.total_qty >= remaining) return true;
        remaining -= level.total_qty;
    }
    return false;
}

bool references_order(const Order& order, const Trade& trade) {
    const auto id = order.Side == Side::Buy ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    return trade.secid == order.secid && id == order.ApplSeqNum;
}

// Validate the complete batch against the original queues before changing the book.
void validate_market_fills(const Order& order, const std::vector<Trade>& fills, const auto& opposite) {
    auto next = fills.begin();
    for (const auto& [price, level] : opposite.levels()) {
        for (const auto& resting : level.orders) {
            Qty available = resting.OrderQty;
            while (available > 0 && next != fills.end()) {
                const auto& trade = *next++;
                const auto id = order.Side == Side::Buy ? trade.OfferApplSeqNum : trade.BidApplSeqNum;
                if (id != resting.ApplSeqNum || trade.TradePrice != price || trade.TradeQty > available) {
                    throw std::runtime_error("market trade mismatch at sequenceNo=" +
                        std::to_string(trade.sequenceNo) + " for order " +
                        std::to_string(order.ApplSeqNum) + ", expected passive order " +
                        std::to_string(resting.ApplSeqNum) + " price_raw=" + std::to_string(price) +
                        " available=" + std::to_string(available) + ", actual " +
                        describe(trade.BidApplSeqNum, trade.OfferApplSeqNum, trade.TradePrice, trade.TradeQty));
                }
                available -= trade.TradeQty;
            }
            if (next == fills.end()) return;
        }
    }
    if (next != fills.end())
        throw std::runtime_error("market trade mismatch: no passive order for sequenceNo=" +
                                 std::to_string(next->sequenceNo) + " for order " +
                                 std::to_string(order.ApplSeqNum));
}

} // namespace

void TradeStats::update(Price price, Qty qty) {
    constexpr auto max_amount = std::numeric_limits<std::int64_t>::max();
    if (price > (max_amount - cto) / qty)
        throw std::overflow_error("turnover overflow");

    if (nts == 0) opx = price;
    ++nts;
    cvl += qty;
    cto += price * qty;
    lpr = price;
}

void MatchingEngine::emit_snapshot(const auto& message) const {
    const auto secid = snapshot_secid_.value_or(message.secid);
    if (snapshot_sink_) snapshot_sink_(make_snapshot(message, book_, stats_, secid));
}

void MatchingEngine::record_fill(const Fill& fill) {
    stats_.update(fill.price, fill.qty);
    if (fill_sink_) fill_sink_(fill, stats_);
}

void MatchingEngine::match(Order& order, auto& own, auto& opposite) {
    const bool buy = order.Side == Side::Buy;
    const bool sweep = order.OrderType == OrderType::Market && order.Price == 0 &&
                       market_mode_ == MarketMode::Sweep;
    while (order.OrderQty > 0 && !opposite.empty()) {
        const auto& resting = opposite.best_order();
        if (!sweep && !crosses(order, resting.Price)) break;

        const Qty qty = std::min(order.OrderQty, resting.OrderQty);
        const Fill fill{
            buy ? order.ApplSeqNum : resting.ApplSeqNum,
            buy ? resting.ApplSeqNum : order.ApplSeqNum,
            resting.Price, qty, order.ApplSeqNum, order.clockAtArrival
        };
        pending_fills_.push_back(fill);
        order.OrderQty -= qty;
        opposite.reduce(resting.ApplSeqNum, qty);  // May erase resting.
        record_fill(fill);
    }
    if (order.OrderQty == 0) return;
    if (sweep)
        throw std::runtime_error("market sweep ran out of liquidity, remaining=" +
                                 std::to_string(order.OrderQty));
    own.add(order);
}

bool MatchingEngine::submit(Order& order, auto& own, auto& opposite) {
    if (!is_continuous(order.TransactTime)) {
        if (order.OrderType == OrderType::Market) return false;
        own.add(order);
        return true;
    }

    switch (order.OrderType) {
    case OrderType::Limit:
        break;
    case OrderType::OwnBest:
        if (own.empty()) {
            // The exchange cancels an own-best order when its own side has no quote.
            // Keep the order snapshot behavior, but let the later 4 report use the
            // automatic-cancellation index instead of looking in the book.
            expect_full_cancel(order);
            return true;
        }
        order.Price = own.best_price();
        break;
    case OrderType::Market:
        if (market_mode_ == MarketMode::Reported) {
            const Price best = opposite.empty() ? 0 : opposite.best_price();
            pending_market_ = PendingMarket{order, best};
            return false;
        }
        if (is_priced_market_order(order)) {
            if (!can_fill_entire_order(order, opposite)) {
                expect_full_cancel(order);
                return false;
            }
        } else if (market_mode_ == MarketMode::OppositeBest) {
            if (opposite.empty()) return true;
            order.Price = opposite.best_price();
        }
        break;
    }
    match(order, own, opposite);
    return true;
}

bool MatchingEngine::process(Order order, const Trade* next_trade) {
    // A new Order carries the next visible book state. Apply an unfinished
    // market order before it, but let this Order's Snapshot represent both.
    finalize_market(false, false);
    if (market_mode_ != MarketMode::Reported && next_trade && order.OrderType == OrderType::Market &&
        is_continuous(order.TransactTime) && is_continuous(next_trade->TransactTime) &&
        next_trade->ExecType == ExecutionType::Cancel && references_order(order, *next_trade) &&
        next_trade->TradeQty == order.OrderQty) {
        expect_full_cancel(order);
        return false;
    }
    const bool accepted = order.Side == Side::Buy ? submit(order, book_.bids, book_.asks)
                                                  : submit(order, book_.asks, book_.bids);
    if (accepted && is_continuous(order.TransactTime)) emit_snapshot(order);
    return accepted;
}

void MatchingEngine::process_market_report(const Trade& trade) {
    auto& market = *pending_market_;
    const Qty remaining = market.order.OrderQty - market.filled_qty;
    if (trade.ExecType == ExecutionType::Cancel) {
        if (trade.TradeQty != remaining)
            throw std::runtime_error("cancel quantity mismatch for order " +
                                     std::to_string(market.order.ApplSeqNum) + ", expected " +
                                     std::to_string(remaining) + ", actual " + std::to_string(trade.TradeQty));
        finalize_market(true, false);
        emit_snapshot(trade);
        return;
    }
    if (trade.TradeQty > remaining)
        throw std::runtime_error("market trade mismatch: fill exceeds remaining quantity for order " +
                                 std::to_string(market.order.ApplSeqNum));
    market.fills.push_back(trade);
    market.filled_qty += trade.TradeQty;
    if (market.filled_qty == market.order.OrderQty) finalize_market();
}

void MatchingEngine::apply_market(const PendingMarket& market, bool cancelled,
                                  bool emit_order_snapshot, auto& own, auto& opposite) {
    const auto& order = market.order;
    validate_market_fills(order, market.fills, opposite);
    for (const auto& trade : market.fills) {
        const auto id = order.Side == Side::Buy ? trade.OfferApplSeqNum : trade.BidApplSeqNum;
        opposite.reduce(id, trade.TradeQty);
        record_fill({trade.BidApplSeqNum, trade.OfferApplSeqNum, trade.TradePrice,
                     trade.TradeQty, order.ApplSeqNum, order.clockAtArrival});
    }

    const Qty remaining = order.OrderQty - market.filled_qty;
    if (!cancelled && remaining > 0) {
        // FIFO validation ensures all trades were at the initial best if the last was.
        if (market.fills.back().TradePrice == market.initial_best &&
            (opposite.empty() || opposite.best_price() != market.initial_best)) {
            Order passive = order;
            passive.Price = market.initial_best;
            passive.OrderQty = remaining;
            own.add(passive);
        } else {
            std::cerr << "Ambiguous market remainder without cancel: sequenceNo=" << order.sequenceNo
                      << " ApplSeqNum=" << order.ApplSeqNum << " filled=" << market.filled_qty
                      << " remaining=" << remaining << " (assuming cancelled)\n";
        }
    }
    if (emit_order_snapshot) emit_snapshot(order);
}

void MatchingEngine::finalize_market(bool cancelled, bool emit_order_snapshot) {
    if (!pending_market_) return;
    const auto& market = *pending_market_;
    // A market order without fills has no book effect or order snapshot.
    if (!market.fills.empty()) {
        if (market.order.Side == Side::Buy)
            apply_market(market, cancelled, emit_order_snapshot, book_.bids, book_.asks);
        else
            apply_market(market, cancelled, emit_order_snapshot, book_.asks, book_.bids);
    }
    for (const auto& cancel : market.deferred_cancels) process_cancel(cancel);
    pending_market_.reset();
}

void MatchingEngine::expect_full_cancel(const Order& order) {
    auto& cancelled = order.Side == Side::Buy ? cancelled_bids_ : cancelled_asks_;
    cancelled.emplace(order.ApplSeqNum, order.OrderQty);
}

void MatchingEngine::confirm_fill(const Trade& trade) {
    if (pending_fills_.empty() || !pending_fills_.front().matches(trade)) {
        const auto expected = pending_fills_.empty() ? "none" : describe(pending_fills_.front());
        const auto actual = describe(trade.BidApplSeqNum, trade.OfferApplSeqNum,
                                     trade.TradePrice, trade.TradeQty);
        throw std::runtime_error("trade mismatch\n  expected " + expected + "\n  actual   " + actual);
    }
    pending_fills_.pop_front();
}

void MatchingEngine::process_cancel(const Trade& trade) {
    const bool buy = trade.BidApplSeqNum != 0;
    const auto id = buy ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    auto& cancelled = buy ? cancelled_bids_ : cancelled_asks_;
    if (const auto it = cancelled.find(id); it != cancelled.end()) {
        if (it->second != trade.TradeQty)
            throw std::runtime_error("cancel quantity mismatch for order " + std::to_string(id) +
                                     ", expected " + std::to_string(it->second) +
                                     ", actual " + std::to_string(trade.TradeQty));
        cancelled.erase(it);
    } else if (buy) {
        book_.bids.reduce(id, trade.TradeQty);
    } else {
        book_.asks.reduce(id, trade.TradeQty);
    }
    if (is_continuous(trade.TransactTime)) emit_snapshot(trade);
}

void MatchingEngine::process(const Trade& trade) {
    if (pending_market_) {
        const auto start = pending_market_->order.TransactTime;
        if (!is_continuous(trade.TransactTime) ||
            (start < 113'000'000 && trade.TransactTime >= 130'000'000)) {
            finalize_market();
        } else if (references_order(pending_market_->order, trade)) {
            process_market_report(trade);
            return;
        } else if (trade.ExecType == ExecutionType::Cancel) {
            pending_market_->deferred_cancels.push_back(trade);
            return;
        }
    }
    if (trade.ExecType == ExecutionType::Cancel) {
        process_cancel(trade);
        return;
    }

    if (is_continuous(trade.TransactTime)) {
        // Matching the incoming order already changed the book and stats.
        confirm_fill(trade);
        return;
    }

    // Auction fills are authoritative. Both orders are still on the book.
    book_.bids.reduce(trade.BidApplSeqNum, trade.TradeQty);
    book_.asks.reduce(trade.OfferApplSeqNum, trade.TradeQty);
    stats_.update(trade);
}

void MatchingEngine::finish() {
    finalize_market();
    if (!pending_fills_.empty())
        throw std::runtime_error("end of input with " + std::to_string(pending_fills_.size()) +
                                 " unconfirmed fill(s), next expected " +
                                 describe(pending_fills_.front()));
}

} // namespace jq
