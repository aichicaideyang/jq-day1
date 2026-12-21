#pragma once

#include "jq/matching_engine.hpp"

#include <array>
#include <ostream>

namespace jq {

inline constexpr std::size_t depth = 5;

struct Snapshot {
    std::int64_t caa;
    SecurityId secid;
    Seq sno;
    OrderId asn;
    std::uint64_t tst;
    std::uint64_t nts;
    Qty cvl;
    std::int64_t cto;
    Price lpr;
    Price opx;
    std::array<Price, depth> bp{}, ap{};
    std::array<Qty, depth> bs{}, as{};
};

inline void fill_depth(const auto& side, std::array<Price, depth>& prices,
                       std::array<Qty, depth>& quantities) {
    std::size_t i = 0;
    for (const auto& [price, level] : side.levels()) {
        prices[i] = price;
        quantities[i] = level.total_qty;
        if (++i == depth) break;
    }
}

inline Snapshot make_snapshot(const auto& event, const OrderBook& book,
                              const TradeStats& stats, SecurityId security_id) {
    Snapshot snapshot{event.clockAtArrival, security_id, event.sequenceNo,
                      event.ApplSeqNum, event.TransactTime, stats.nts, stats.cvl,
                      stats.cto, stats.lpr, stats.opx};
    fill_depth(book.bids, snapshot.bp, snapshot.bs);
    fill_depth(book.asks, snapshot.ap, snapshot.as);
    return snapshot;
}

inline Snapshot make_snapshot(const auto& event, const OrderBook& book, const TradeStats& stats) {
    return make_snapshot(event, book, stats, event.SecurityID);
}

void write_header(std::ostream& out);
void write_snapshot(std::ostream& out, const Snapshot& snapshot);

} // namespace jq
