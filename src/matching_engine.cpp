#include "jq/matching_engine.hpp"

#include <algorithm>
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

bool reports_full_market_cancel(const Order& order, const Trade& trade) {
    const auto cancelled_id = order.Side == Side::Buy ? trade.BidApplSeqNum : trade.OfferApplSeqNum;
    return order.OrderType == OrderType::Market && is_continuous(order.TransactTime) &&
           trade.ExecType == ExecutionType::Cancel && is_continuous(trade.TransactTime) &&
           trade.SecurityID == order.SecurityID && trade.ChannelNo == order.ChannelNo &&
           cancelled_id == order.ApplSeqNum && trade.TradeQty == order.OrderQty;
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
        stats_.update(fill.price, fill.qty);
        order.OrderQty -= qty;
        opposite.reduce(resting.ApplSeqNum, qty);  // May erase resting.
        if (fill_sink_) fill_sink_(fill, stats_);
    }
    if (order.OrderQty == 0) return;
    if (sweep)
        throw std::runtime_error("market sweep ran out of liquidity, remaining=" +
                                 std::to_string(order.OrderQty));
    own.add(order);
}

bool MatchingEngine::submit(Order& order, auto& own, auto& opposite) {
    if (!is_continuous(order.TransactTime)) {
        if (is_priced_market_order(order)) return false;
        own.add(order);
        return true;
    }

    switch (order.OrderType) {
    case OrderType::Limit:
        break;
    case OrderType::OwnBest:
        if (own.empty()) return true;
        order.Price = own.best_price();
        break;
    case OrderType::Market:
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
    if (next_trade && reports_full_market_cancel(order, *next_trade)) {
        expect_full_cancel(order);
        return false;
    }
    if (order.Side == Side::Buy) return submit(order, book_.bids, book_.asks);
    return submit(order, book_.asks, book_.bids);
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

void MatchingEngine::process(const Trade& trade) {
    if (trade.ExecType == ExecutionType::Cancel) {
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

void MatchingEngine::finish() const {
    if (!pending_fills_.empty())
        throw std::runtime_error("end of input with " + std::to_string(pending_fills_.size()) +
                                 " unconfirmed fill(s), next expected " +
                                 describe(pending_fills_.front()));
}

} // namespace jq
