#pragma once

#include "jq/types.hpp"

#include <optional>
#include <variant>

namespace jq {

enum class OrderType { Limit, MarketIOC, OwnBest };

struct Order {
    OrderId id;
    Price price;
    Qty qty;
    Seq seq;
};

struct Submission {
    Side side;
    Order order;
    OrderType type;
};

struct Cancel {
    Side side;
    OrderId id;
    Qty qty;
};

struct Fill {
    OrderId buy_id;
    OrderId sell_id;
    Price price;
    Qty qty;
};

struct Event {
    Seq seq;
    Time time;
    std::optional<Channel> channel;
    std::variant<Submission, Cancel, Fill> data;
};

} // namespace jq
