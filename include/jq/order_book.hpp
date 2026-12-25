#pragma once

#include "jq/events.hpp"

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace jq {

struct PriceLevel {
    Qty total_qty = 0;
    std::list<Order> orders;  // FIFO, OrderQty is the remaining quantity.
};

template<class Compare>
class BookSide {
public:
    using Levels = std::map<Price, PriceLevel, Compare>;

    BookSide() {
        // Keep the first batch of resting-order inserts from repeatedly
        // growing the order-ID index. The map may still grow if needed.
        index_.reserve(initial_index_capacity);
    }
    // The index holds iterators into this side's own price levels and queues.
    BookSide(const BookSide&) = delete;
    BookSide& operator=(const BookSide&) = delete;

    bool empty() const { return levels_.empty(); }
    const Levels& levels() const { return levels_; }

    // Call only on a nonempty side. Both comparators put the best price first.
    Price best_price() const { return levels_.begin()->first; }
    const Order& best_order() const { return levels_.begin()->second.orders.front(); }

    void add(const Order& order) {
        auto [entry, inserted] = index_.try_emplace(order.ApplSeqNum);
        if (!inserted)
            throw std::runtime_error("duplicate order " + std::to_string(order.ApplSeqNum));

        auto level = levels_.try_emplace(order.Price).first;
        auto& queue = level->second.orders;
        auto position = queue.insert(queue.end(), order);
        level->second.total_qty += order.OrderQty;
        entry->second = {level, position};
    }

    void reduce(OrderId id, Qty qty) {
        auto entry = index_.find(id);
        if (entry == index_.end())
            throw std::runtime_error("unknown order " + std::to_string(id));

        auto [level, order] = entry->second;
        if (qty <= 0 || qty > order->OrderQty)
            throw std::runtime_error("order " + std::to_string(id) + " reduction " +
                                     std::to_string(qty) + ", remaining " +
                                     std::to_string(order->OrderQty));

        order->OrderQty -= qty;
        level->second.total_qty -= qty;
        if (order->OrderQty == 0) {
            level->second.orders.erase(order);
            index_.erase(entry);
            if (level->second.orders.empty()) levels_.erase(level);
        }
    }

private:
    static constexpr std::size_t initial_index_capacity = 4096;

    struct Handle {
        typename Levels::iterator level;
        std::list<Order>::iterator order;
    };

    Levels levels_;
    std::unordered_map<OrderId, Handle> index_;
};

using BidSide = BookSide<std::greater<Price>>;
using AskSide = BookSide<std::less<Price>>;

struct OrderBook {
    BidSide bids;
    AskSide asks;
};

} // namespace jq
