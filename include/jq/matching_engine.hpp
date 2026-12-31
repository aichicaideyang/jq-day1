#pragma once

#include "jq/order_book.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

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
    void update_amount(Price price, Qty qty, std::int64_t amount);
    void update(const Trade& trade) {
        update_amount(trade.TradePrice, trade.TradeQty, trade.TradeMoney);
    }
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

enum class MarketMode { Reported, OppositeBest, Sweep };

class TradeMismatch final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Snapshot;

class MatchingEngine {
public:
    using FillSink = std::function<void(const Fill&, const TradeStats&)>;
    using SnapshotSink = std::function<void(const Snapshot&)>;

    explicit MatchingEngine(MarketMode mode = MarketMode::Reported) : market_mode_(mode) {}

    void enable_price_cage(Price tick_size = 100);
    void set_fill_sink(FillSink sink) { fill_sink_ = std::move(sink); }
    void set_snapshot_sink(SnapshotSink sink) { snapshot_sink_ = std::move(sink); }
    // The optional lookahead is used only by the two predictive comparison modes.
    // False means deferred or discarded. Only the snapshot sink determines output.
    bool process(Order order, const Trade* next_trade = nullptr);
    void process(const Trade& trade);
    // Recover a CYB trade that arrived before the best-price cancellation that
    // released its frozen order. The first trade is consumed and its snapshot
    // is emitted immediately. The later cancellation is only an acknowledgement.
    bool recover_cyb_trade_before_cancel(const Trade& trade);
    bool has_pending_cyb_recovery() const { return pending_cyb_recovery_.has_value(); }
    void finish();

    const OrderBook& book() const { return book_; }
    const TradeStats& stats() const { return stats_; }

private:
    struct PendingMarket {
        Order order;
        Price initial_best;
        Price five_level_fill_price;  // Last price needed at entry, or 0 if five levels cannot fill it.
        Qty filled_qty = 0;
        std::vector<Trade> fills{};

        bool can_match_remainder() const {
            // A trade beyond the initial best rules out an opposite-best order.
            return five_level_fill_price != 0 && !fills.empty() && fills.back().TradePrice != initial_best;
        }
    };

    struct PendingCybRecovery {
        bool cancelled_bid;
        OrderId cancelled_id;
        Qty cancelled_qty;
        std::uint64_t transact_time;
    };

    MarketMode market_mode_;
    bool price_cage_enabled_ = false;
    Price price_tick_size_ = 100;
    OrderBook book_;
    TradeStats stats_;
    std::deque<Fill> pending_fills_;
    std::optional<PendingMarket> pending_market_;
    std::optional<PendingCybRecovery> pending_cyb_recovery_;
    // Automatically cancelled orders may receive a full-size cancellation in the feed.
    std::unordered_map<OrderId, Qty> cancelled_bids_, cancelled_asks_;
    using FrozenOrders = std::map<Seq, Order>;
    FrozenOrders frozen_orders_;
    std::unordered_map<OrderId, FrozenOrders::iterator> frozen_index_;
    FillSink fill_sink_;
    SnapshotSink snapshot_sink_;

    bool submit(Order& order, auto& own, auto& opposite);
    void match(Order& order, auto& own, auto& opposite);
    void emit_snapshot(const auto& message) const;
    void record_fill(const Fill& fill);
    void process_market_report(const Trade& trade);
    void finalize_market(bool cancelled = false, bool emit_order_snapshot = true);
    void apply_market(const PendingMarket& market, bool cancelled, bool emit_order_snapshot,
                      auto& own, auto& opposite);
    void process_cancel(const Trade& trade);
    bool outside_price_cage(const Order& order) const;
    void freeze(const Order& order);
    bool cancel_frozen(const Trade& trade);
    void release_frozen();
    void expect_full_cancel(const Order& order);
    void confirm_fill(const Trade& trade);
};

} // namespace jq
