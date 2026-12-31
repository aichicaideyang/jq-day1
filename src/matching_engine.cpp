#include "jq/matching_engine.hpp"
#include "jq/snapshot.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <ranges>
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

// Return the last price needed to fill the entire order within the supplied levels.
Price full_fill_price(const Order& order, const auto& levels) {
    Qty remaining = order.OrderQty;
    for (const auto& [price, level] : levels) {
        if (order.Price != 0 && !crosses(order, price)) break;
        if (level.total_qty >= remaining) return price;
        remaining -= level.total_qty;
    }
    return 0;
}

bool references_order(const Order& order, const Trade& trade) {
    const auto id = order.Side == Side::Buy ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    return trade.secid == order.secid && id == order.ApplSeqNum;
}

bool thaw_precedes(const Order& candidate, const Order& current) {
    if (candidate.Side != current.Side)
        return candidate.sequenceNo < current.sequenceNo;
    if (candidate.Price != current.Price) {
        if (candidate.Side == Side::Buy) return candidate.Price > current.Price;
        return candidate.Price < current.Price;
    }
    return candidate.sequenceNo < current.sequenceNo;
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

void MatchingEngine::enable_price_cage(Price tick_size) {
    if (tick_size <= 0) throw std::invalid_argument("price tick size must be positive");
    price_cage_enabled_ = true;
    price_tick_size_ = tick_size;
}

void TradeStats::update(Price price, Qty qty) {
    constexpr auto max_amount = std::numeric_limits<std::int64_t>::max();
    if (price > max_amount / qty)
        throw std::overflow_error("turnover overflow");
    update_amount(price, qty, price * qty);
}

void TradeStats::update_amount(Price price, Qty qty, std::int64_t amount) {
    constexpr auto max_amount = std::numeric_limits<std::int64_t>::max();
    if (qty <= 0 || amount < 0 || amount > max_amount - cto)
        throw std::overflow_error("turnover overflow");

    if (nts == 0) opx = price;
    ++nts;
    cvl += qty;
    cto += amount;
    lpr = price;
}

void MatchingEngine::emit_snapshot(const auto& message) const {
    if (snapshot_sink_) snapshot_sink_(make_snapshot(message, book_, stats_));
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
            // Five-level IOC counts price levels at entry, before any reported fills.
            const Price fill_price = full_fill_price(order, opposite.levels() | std::views::take(5));
            if (best > 0 && fill_price == best) {
                order.Price = best;
                break;
            }
            pending_market_ = PendingMarket{order, best, fill_price};
            return false;
        }
        if (is_priced_market_order(order)) {
            if (full_fill_price(order, opposite.levels()) == 0) {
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

bool MatchingEngine::outside_price_cage(const Order& order) const {
    if (!price_cage_enabled_ || order.OrderType != OrderType::Limit ||
        !is_continuous(order.TransactTime)) {
        return false;
    }

    Price base = 0;
    if (order.Side == Side::Buy) {
        if (!book_.asks.empty()) base = book_.asks.best_price();
        else if (!book_.bids.empty()) base = book_.bids.best_price();
    } else {
        if (!book_.bids.empty()) base = book_.bids.best_price();
        else if (!book_.asks.empty()) base = book_.asks.best_price();
    }
    if (base <= 0) base = stats_.lpr;
    if (base <= 0) return false;

    const auto round_ratio_to_tick = [this](Price base, Price numerator) {
        const Price denominator = 100 * price_tick_size_;
        const Price scaled = base * numerator;
        const Price quotient = scaled / denominator;
        const Price remainder = scaled % denominator;
        const Price rounded = quotient + (remainder * 2 >= denominator ? 1 : 0);
        return rounded * price_tick_size_;
    };
    const Price upper_by_percent = round_ratio_to_tick(base, 102);
    const Price lower_by_percent = round_ratio_to_tick(base, 98);
    const Price upper = std::max(upper_by_percent, base + price_tick_size_);
    const Price lower = std::max<Price>(0, std::min(lower_by_percent, base - price_tick_size_));
    return order.Side == Side::Buy ? order.Price > upper : order.Price < lower;
}

void MatchingEngine::freeze(const Order& order) {
    const auto [entry, inserted] = frozen_orders_.emplace(order.sequenceNo, order);
    if (!inserted) throw std::runtime_error("duplicate frozen sequenceNo " +
                                           std::to_string(order.sequenceNo));
    if (!frozen_index_.emplace(order.ApplSeqNum, entry).second) {
        frozen_orders_.erase(entry);
        throw std::runtime_error("duplicate frozen order " + std::to_string(order.ApplSeqNum));
    }
}

bool MatchingEngine::cancel_frozen(const Trade& trade) {
    const OrderId id = trade.BidApplSeqNum ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    const auto index = frozen_index_.find(id);
    if (index == frozen_index_.end()) return false;
    const auto frozen = index->second;
    if (trade.TradeQty != frozen->second.OrderQty)
        throw std::runtime_error("frozen order cancellation quantity mismatch for order " +
                                 std::to_string(id) + ", expected " +
                                 std::to_string(frozen->second.OrderQty) + ", actual " +
                                 std::to_string(trade.TradeQty));
    frozen_index_.erase(index);
    frozen_orders_.erase(frozen);
    return true;
}

void MatchingEngine::release_frozen() {
    if (!price_cage_enabled_ || frozen_orders_.empty()) return;

    for (;;) {
        auto selected = frozen_orders_.end();
        for (auto it = frozen_orders_.begin(); it != frozen_orders_.end(); ++it) {
            if (outside_price_cage(it->second)) continue;

            if (selected == frozen_orders_.end()) {
                selected = it;
                continue;
            }

            if (thaw_precedes(it->second, selected->second)) selected = it;
        }
        if (selected == frozen_orders_.end()) return;

        Order order = selected->second;
        frozen_index_.erase(order.ApplSeqNum);
        frozen_orders_.erase(selected);
        if (order.Side == Side::Buy)
            match(order, book_.bids, book_.asks);
        else
            match(order, book_.asks, book_.bids);
    }
}

bool MatchingEngine::recover_cyb_trade_before_cancel(const Trade& trade) {
    if (!price_cage_enabled_ || trade.ExecType != ExecutionType::Trade ||
        !is_continuous(trade.TransactTime) || pending_cyb_recovery_ ||
        !pending_fills_.empty()) {
        return false;
    }

    // A pending market with no received fills has no state to settle before
    // the inferred cancellation. A partially reported market is ambiguous.
    if (pending_market_ && !pending_market_->fills.empty()) return false;
    if (pending_market_) {
        finalize_market(false, false);
        release_frozen();
    }

    const auto bid_frozen = frozen_index_.find(trade.BidApplSeqNum);
    const auto offer_frozen = frozen_index_.find(trade.OfferApplSeqNum);
    if ((bid_frozen == frozen_index_.end()) == (offer_frozen == frozen_index_.end()))
        return false;

    const bool frozen_buy = bid_frozen != frozen_index_.end();
    const auto frozen = frozen_buy ? bid_frozen : offer_frozen;
    const auto& frozen_order = frozen->second->second;

    // The trade must reference the frozen order on its own side and must have
    // crossed the visible best quote that the missing cancellation removed.
    // With one cancellation, its passive order must be the FIFO head at the
    // next visible price level. Searching arbitrary deeper levels would allow
    // a trade that still needs another best-price cancellation to be inferred.
    if (frozen_buy) {
        if (trade.BidApplSeqNum != frozen_order.ApplSeqNum || book_.asks.empty()) {
            return false;
        }
        const auto best = book_.asks.levels().begin();
        auto next = best;
        ++next;
        if (next == book_.asks.levels().end() || trade.TradePrice != next->first ||
            next->second.orders.empty() ||
            next->second.orders.front().ApplSeqNum != trade.OfferApplSeqNum ||
            best->second.orders.size() != 1) {
            return false;
        }
        const auto cancelled = best->second.orders.front();
        pending_cyb_recovery_ = PendingCybRecovery{
            false, cancelled.ApplSeqNum, cancelled.OrderQty, trade.TransactTime};
        book_.asks.reduce(cancelled.ApplSeqNum, cancelled.OrderQty);
    } else {
        if (trade.OfferApplSeqNum != frozen_order.ApplSeqNum || book_.bids.empty()) {
            return false;
        }
        const auto best = book_.bids.levels().begin();
        auto next = best;
        ++next;
        if (next == book_.bids.levels().end() || trade.TradePrice != next->first ||
            next->second.orders.empty() ||
            next->second.orders.front().ApplSeqNum != trade.BidApplSeqNum ||
            best->second.orders.size() != 1) {
            return false;
        }
        const auto cancelled = best->second.orders.front();
        pending_cyb_recovery_ = PendingCybRecovery{
            true, cancelled.ApplSeqNum, cancelled.OrderQty, trade.TransactTime};
        book_.bids.reduce(cancelled.ApplSeqNum, cancelled.OrderQty);
    }

    release_frozen();
    // The inferred cancellation must have released a prediction matching the
    // first early trade. Consume it here so the feed trade is not double-counted.
    confirm_fill(trade);
    emit_snapshot(trade);
    return true;
}

bool MatchingEngine::process(Order order, const Trade* next_trade) {
    // A new Order carries the next visible book state. Apply an unfinished
    // market order before it, but let this Order's Snapshot represent both.
    finalize_market(false, false);
    release_frozen();
    if (market_mode_ != MarketMode::Reported && next_trade && order.OrderType == OrderType::Market &&
        is_continuous(order.TransactTime) && is_continuous(next_trade->TransactTime) &&
        next_trade->ExecType == ExecutionType::Cancel && references_order(order, *next_trade) &&
        next_trade->TradeQty == order.OrderQty) {
        expect_full_cancel(order);
        return false;
    }
    if (price_cage_enabled_ && outside_price_cage(order)) {
        freeze(order);
        if (is_continuous(order.TransactTime)) emit_snapshot(order);
        return false;
    }
    const bool accepted = order.Side == Side::Buy ? submit(order, book_.bids, book_.asks)
                                                  : submit(order, book_.asks, book_.bids);
    release_frozen();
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
        release_frozen();
        emit_snapshot(trade);
        return;
    }
    if (trade.TradeQty > remaining)
        throw std::runtime_error("market trade mismatch: fill exceeds remaining quantity for order " +
                                 std::to_string(market.order.ApplSeqNum));
    market.fills.push_back(trade);
    market.filled_qty += trade.TradeQty;
    if (market.filled_qty == market.order.OrderQty || market.can_match_remainder()) {
        const Order snapshot_order = market.order;
        finalize_market(false, false);
        release_frozen();
        emit_snapshot(snapshot_order);
    }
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
        Order remainder = order;
        remainder.OrderQty = remaining;
        if (market.can_match_remainder()) {
            // Only the unreported suffix needs predictions and later confirmation.
            remainder.Price = market.five_level_fill_price;
            match(remainder, own, opposite);
        } else if (market.fills.back().TradePrice == market.initial_best &&
                   (opposite.empty() || opposite.best_price() != market.initial_best)) {
            remainder.Price = market.initial_best;
            own.add(remainder);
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
        throw TradeMismatch("trade mismatch\n  expected " + expected + "\n  actual   " + actual);
    }
    pending_fills_.pop_front();
}

void MatchingEngine::process_cancel(const Trade& trade) {
    const bool buy = trade.BidApplSeqNum != 0;
    const auto id = buy ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    if (cancel_frozen(trade)) {
        if (is_continuous(trade.TransactTime)) emit_snapshot(trade);
        return;
    }
    auto& cancelled = buy ? cancelled_bids_ : cancelled_asks_;
    if (const auto it = cancelled.find(id); it != cancelled.end()) {
        if (it->second != trade.TradeQty)
            throw std::runtime_error("cancel quantity mismatch for order " + std::to_string(id) +
                                     ", expected " + std::to_string(it->second) +
                                     ", actual " + std::to_string(trade.TradeQty));
        cancelled.erase(it);
    } else {
        bool best_changed = false;
        if (buy) {
            const Price previous_best = book_.bids.empty() ? 0 : book_.bids.best_price();
            book_.bids.reduce(id, trade.TradeQty);
            const Price current_best = book_.bids.empty() ? 0 : book_.bids.best_price();
            best_changed = previous_best != current_best;
        } else {
            const Price previous_best = book_.asks.empty() ? 0 : book_.asks.best_price();
            book_.asks.reduce(id, trade.TradeQty);
            const Price current_best = book_.asks.empty() ? 0 : book_.asks.best_price();
            best_changed = previous_best != current_best;
        }
        if (best_changed) release_frozen();
    }
    if (is_continuous(trade.TransactTime)) emit_snapshot(trade);
}

void MatchingEngine::process(const Trade& trade) {
    if (pending_cyb_recovery_) {
        const auto& recovery = *pending_cyb_recovery_;
        if (trade.TransactTime != recovery.transact_time)
            throw std::runtime_error("missing CYB cancellation before TransactTime changed");
        if (trade.ExecType == ExecutionType::Cancel) {
            const bool cancelled_bid = trade.BidApplSeqNum != 0;
            const OrderId cancelled_id = cancelled_bid ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
            if (cancelled_bid != recovery.cancelled_bid || cancelled_id != recovery.cancelled_id ||
                trade.TradeQty != recovery.cancelled_qty) {
                throw std::runtime_error("CYB cancellation does not match the inferred best-price cancellation");
            }
            pending_cyb_recovery_.reset();
            return;
        }
        if (trade.ExecType == ExecutionType::Trade) {
            confirm_fill(trade);
            return;
        }
        throw std::runtime_error("unexpected execution type during CYB recovery");
    }

    if (pending_market_) {
        const auto start = pending_market_->order.TransactTime;
        if (!is_continuous(trade.TransactTime) ||
            (start < 113'000'000 && trade.TransactTime >= 130'000'000)) {
            finalize_market();
        } else if (references_order(pending_market_->order, trade)) {
            process_market_report(trade);
            return;
        } else if (trade.ExecType == ExecutionType::Cancel) {
            // Like a new order, an unrelated cancel ends the aggressive phase.
            // Settle and thaw first, then let the cancel carry the snapshot.
            finalize_market(false, false);
            release_frozen();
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
    if (pending_cyb_recovery_)
        throw std::runtime_error("end of input before inferred CYB cancellation");
    finalize_market();
    release_frozen();
    if (!pending_fills_.empty())
        throw std::runtime_error("end of input with " + std::to_string(pending_fills_.size()) +
                                 " unconfirmed fill(s), next expected " +
                                 describe(pending_fills_.front()));
}

} // namespace jq
