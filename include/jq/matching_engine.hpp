#pragma once

#include "jq/order_book.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <unordered_map>
#include <utility>

namespace jq {

// Exchange time has the format HHMMSSmmm and determines the trading phase.
constexpr bool is_continuous(std::uint64_t time) {
    return (time >= 93'000'000 && time < 113'000'000) ||
           (time >= 130'000'000 && time < 145'700'000);
}

struct TradeStats {
    std::uint64_t nts = 0;
    Qty cvl = 0;
    std::int64_t cto = 0;  // 10^-4 yuan, like Price
    Price lpr = 0;
    Price opx = 0;

    void update(Price price, Qty qty);
    void update(const Trade& trade) { update(trade.TradePrice, trade.TradeQty); }
};

struct Fill {
    OrderId buy_id;
    OrderId sell_id;
    Price price;
    Qty qty;

    OrderId incoming_id;
    std::int64_t incoming_caa;

    bool matches(const Trade& trade) const {
        return buy_id == trade.BidApplSeqNum && sell_id == trade.OfferApplSeqNum &&
               price == trade.TradePrice && qty == trade.TradeQty;
    }
};

enum class MarketMode { OppositeBest, Sweep };

class MatchingEngine {
public:
    using FillSink = std::function<void(const Fill&, const TradeStats&)>;

    explicit MatchingEngine(MarketMode mode = MarketMode::Sweep) : market_mode_(mode) {}

    void set_fill_sink(FillSink sink) { fill_sink_ = std::move(sink); }
    bool process(Order order, const Trade* next_trade = nullptr);  // False for a discarded order.
    void process(const Trade& trade);
    void finish() const;

    const OrderBook& book() const { return book_; }
    const TradeStats& stats() const { return stats_; }

private:
    MarketMode market_mode_;
    OrderBook book_;
    TradeStats stats_;
    std::deque<Fill> pending_fills_;
    // Automatically cancelled orders may receive a full-size cancellation in the feed.
    std::unordered_map<OrderId, Qty> cancelled_bids_, cancelled_asks_;
    FillSink fill_sink_;

    bool submit(Order& order, auto& own, auto& opposite);
    void match(Order& order, auto& own, auto& opposite);
    void expect_full_cancel(const Order& order);
    void confirm_fill(const Trade& trade);
};

} // namespace jq
