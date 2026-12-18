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
    const bool sweep = order.OrderType == OrderType::Market && market_mode_ == MarketMode::Sweep;
    while (order.OrderQty > 0 && !opposite.empty()) {
        const auto& resting = opposite.best_order();
        if (!sweep && (buy ? order.Price < resting.Price : order.Price > resting.Price)) break;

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

void MatchingEngine::submit(Order& order, auto& own, auto& opposite) {
    if (!is_continuous(order.TransactTime)) {
        own.add(order);
        return;
    }

    switch (order.OrderType) {
    case OrderType::Limit:
        break;
    case OrderType::OwnBest:
        if (own.empty()) return;
        order.Price = own.best_price();
        break;
    case OrderType::Market:
        // In OppositeBest mode, the price is fixed at entry.
        if (market_mode_ == MarketMode::OppositeBest) {
            if (opposite.empty()) return;
            order.Price = opposite.best_price();
        }
        break;
    }
    match(order, own, opposite);
}

void MatchingEngine::process(Order order) {
    if (is_priced_market_order(order)) return;
    if (order.Side == Side::Buy) submit(order, book_.bids, book_.asks);
    else submit(order, book_.asks, book_.bids);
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
        if (trade.BidApplSeqNum) book_.bids.reduce(trade.BidApplSeqNum, trade.TradeQty);
        else book_.asks.reduce(trade.OfferApplSeqNum, trade.TradeQty);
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
