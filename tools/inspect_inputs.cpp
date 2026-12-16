#include "csv.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <variant>

namespace {

struct Totals {
    std::int64_t orders = 0;
    std::int64_t trades = 0;
    std::int64_t cancels = 0;
    std::int64_t volume = 0;
    std::int64_t turnover = 0;
};

constexpr auto max_total = std::numeric_limits<std::int64_t>::max();

void increment(std::int64_t& count) {
    if (count == max_total) throw std::overflow_error("event count overflow");
    ++count;
}

void inspect(jq::Reader& reader, Totals& totals) {
    while (const auto event = reader.next()) {
        if (const auto* fill = std::get_if<jq::Fill>(&event->data)) {
            // Price and quantity are positive. Check the product and sum together.
            if (fill->qty > max_total - totals.volume)
                throw std::overflow_error("volume_shares overflow");
            if (fill->price > (max_total - totals.turnover) / fill->qty)
                throw std::overflow_error("turnover_fen overflow");
            increment(totals.trades);
            totals.volume += fill->qty;
            totals.turnover += fill->price * fill->qty;
        } else if (std::holds_alternative<jq::Cancel>(event->data)) {
            increment(totals.cancels);
        } else {
            increment(totals.orders);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: jq_inspect ORDER.csv TRADE.csv\n";
        return 2;
    }
    try {
        jq::Reader orders(argv[1], jq::Input::Orders);
        jq::Reader trades(argv[2], jq::Input::Trades);
        Totals totals;
        inspect(orders, totals);
        inspect(trades, totals);
        std::cout << "orders=" << totals.orders << " trades=" << totals.trades
                  << " cancels=" << totals.cancels << " volume_shares=" << totals.volume
                  << " turnover_fen=" << totals.turnover << '\n';
    } catch (const std::exception& error) {
        std::cerr << "jq_inspect: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
