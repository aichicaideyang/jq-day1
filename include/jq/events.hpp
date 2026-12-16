#pragma once

#include "jq/types.hpp"

#include <string>
#include <variant>

namespace jq {

// A feed market order does not identify its specific execution policy.
enum class OrderType : char { Market = '1', Limit = '2', OwnBest = 'U' };
enum class ExecutionType : char { Trade = 'F', Cancel = '4' };

// The member names mirror the source columns. Prices are integer fen and
// quantities are shares. TransactTime keeps the source text at full precision.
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
};

using Event = std::variant<Order, Trade>;

} // namespace jq
