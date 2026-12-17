#pragma once

#include "jq/order_book.hpp"

#include <cstdint>
#include <deque>

namespace jq {

// Exchange time is HHMMSSmmm. Arrival time controls replay order only.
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

    void update(const Trade& trade);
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
    explicit MatchingEngine(MarketMode mode = MarketMode::OppositeBest) : market_mode_(mode) {}

    void process(Order order);
    void process(const Trade& trade);
    void finish() const;

    const OrderBook& book() const { return book_; }
    const TradeStats& stats() const { return stats_; }

private:
    MarketMode market_mode_;
    OrderBook book_;
    TradeStats stats_;
    std::deque<Fill> pending_fills_;

    void submit(Order& order, auto& own, auto& opposite);
    void match(Order& order, auto& own, auto& opposite);
    void confirm_fill(const Trade& trade);
};

} // namespace jq
