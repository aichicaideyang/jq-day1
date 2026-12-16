#pragma once

#include "jq/types.hpp"

#include <string>
#include <variant>

namespace jq {

// A feed market order does not identify its specific execution policy.
enum class OrderType { Limit, MarketIOC, OwnBest, Market };
enum class ExecutionType { Trade, Cancel };

// The member names mirror the source columns. Prices are integer fen and
// quantities are shares. TransactTime keeps the source text at full precision.
// The old smoke format leaves unavailable metadata zero-initialized.
struct Order {
    Seq sequenceNo{};
    std::int64_t clockAtArrival{};
    Channel channelNo{};
    std::string SecurityID;
    std::string TransactTime;
    OrderId ApplSeqNum{};     // also the order ID referenced by executions
    jq::Side Side{};
    OrderType OrdType{};
    jq::Price Price{};
    Qty OrderQty{};
    Time time{}; // legacy CSV only, milliseconds since midnight
};

struct Trade {
    Seq sequenceNo{};
    std::int64_t clockAtArrival{};
    Channel channelNo{};
    std::string SecurityID;
    std::string TransactTime;
    Seq ApplSeqNum{}; // this message's number, independent of both order references
    ExecutionType ExecType{};
    OrderId BidApplSeqNum{};
    OrderId OfferApplSeqNum{};
    Price TradePrice{};
    Qty TradeQty{};
    Time time{}; // legacy CSV only
};

using Event = std::variant<Order, Trade>;

} // namespace jq
