#pragma once

#include "jq/types.hpp"

#include <variant>

namespace jq {

// A feed market order does not identify its specific execution policy.
enum class OrderType : char { Market = '1', Limit = '2', OwnBest = 'U' };
enum class ExecutionType : char { Trade = 'F', Cancel = '4' };

// The member names mirror the source columns. Prices use N13(4), and
// quantities are shares. TransactTime holds the source's numeric encoding.
struct Order {
    Seq sequenceNo{};
    std::int64_t clockAtArrival{};
    Channel ChannelNo{};
    SecurityId secid{};
    std::uint64_t TransactTime{};
    OrderId ApplSeqNum{};     // also the order ID referenced by executions
    jq::Side Side{};
    jq::OrderType OrderType{};
    jq::Price Price{};
    Qty OrderQty{};
};

constexpr bool is_priced_market_order(const Order& order) {
    return order.OrderType == OrderType::Market && order.Price != 0;
}

struct Trade {
    Seq sequenceNo{};
    std::int64_t clockAtArrival{};
    Channel ChannelNo{};
    SecurityId secid{};
    std::uint64_t TransactTime{};
    Seq ApplSeqNum{}; // this message's number, independent of both order references
    ExecutionType ExecType{};
    OrderId BidApplSeqNum{};
    OrderId OfferApplSeqNum{};
    Price TradePrice{};
    Qty TradeQty{};
    std::int64_t TradeMoney{};
};

using Event = std::variant<Order, Trade>;

} // namespace jq
