#include "csv.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace {

enum class Trace { None, Orders, Trades };

struct Totals {
    std::int64_t orders = 0;
    std::int64_t trades = 0;
    std::int64_t cancels = 0;
    std::int64_t volume = 0;
    std::int64_t turnover_e4 = 0;
    std::string security;
};

constexpr auto max_total = std::numeric_limits<std::int64_t>::max();

void increment(std::int64_t& count) {
    if (count == max_total) throw std::overflow_error("event count overflow");
    ++count;
}

void apply(const jq::Trade& trade, Totals& totals) {
    if (trade.ExecType == jq::ExecutionType::Cancel) {
        increment(totals.cancels);
        return;
    }
    // Price and quantity are positive. Check the product and sum together.
    if (trade.TradeQty > max_total - totals.volume)
        throw std::overflow_error("volume_shares overflow");
    if (trade.TradePrice > (max_total - totals.turnover_e4) / trade.TradeQty)
        throw std::overflow_error("turnover overflow");
    increment(totals.trades);
    totals.volume += trade.TradeQty;
    totals.turnover_e4 += trade.TradePrice * trade.TradeQty;
}

void write_yuan(std::ostream& output, std::int64_t amount_e4) {
    const auto fraction = std::to_string(amount_e4 % jq::price_units_per_yuan);
    output << amount_e4 / jq::price_units_per_yuan << '.'
           << std::string_view("0000").substr(fraction.size()) << fraction;
}

void write_text(std::string_view text) {
    if (text.find_first_of(",\"") == text.npos) {
        std::cout << text;
        return;
    }
    std::cout << '"';
    for (char ch : text) {
        if (ch == '"') std::cout << '"';
        std::cout << ch;
    }
    std::cout << '"';
}

// Preserve the two clocks and both sequence numbers for snapshot comparisons.
void trace_metadata(const auto& row) {
    write_text(row.SecurityID);
    std::cout << ',' << row.channelNo << ',' << row.sequenceNo << ','
              << row.ApplSeqNum << ',' << row.clockAtArrival << ',';
    write_text(row.TransactTime);
    std::cout << ',';
}

void check_security(const std::string& id, Totals& totals) {
    if (id.empty()) return;
    if (totals.security.empty()) totals.security = id;
    if (id != totals.security) throw std::invalid_argument("SecurityID: expected a single security");
}

void inspect(jq::Reader& reader, Totals& totals, Trace trace) {
    while (const auto event = reader.next()) {
        try {
            if (const auto* order = std::get_if<jq::Order>(&*event)) {
                check_security(order->SecurityID, totals);
                increment(totals.orders);
                if (trace == Trace::Orders) {
                    trace_metadata(*order);
                    std::cout << static_cast<char>(order->Side) << ','
                              << static_cast<char>(order->OrdType) << ',' << order->Price << ','
                              << order->OrderQty << '\n';
                }
            } else {
                const auto& trade = std::get<jq::Trade>(*event);
                check_security(trade.SecurityID, totals);
                apply(trade, totals);
                if (trace == Trace::Trades) {
                    trace_metadata(trade);
                    std::cout << static_cast<char>(trade.ExecType) << ','
                              << trade.BidApplSeqNum << ',' << trade.OfferApplSeqNum << ','
                              << trade.TradePrice << ',' << trade.TradeQty << ','
                              << totals.trades << ',' << totals.volume << ',';
                    write_yuan(std::cout, totals.turnover_e4);
                    std::cout << '\n';
                }
            }
        } catch (const std::exception& error) {
            throw std::runtime_error(reader.location() + error.what());
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    Trace trace = Trace::None;
    if (argc == 4 && std::string_view(argv[3]) == "--trace-orders") trace = Trace::Orders;
    if (argc == 4 && std::string_view(argv[3]) == "--trace-trades") trace = Trace::Trades;
    if (argc != 3 && trace == Trace::None) {
        std::cerr << "usage: jq_inspect ORDER.csv TRADE.csv [--trace-orders|--trace-trades]\n";
        return 2;
    }
    try {
        std::ios::sync_with_stdio(false);
        jq::Reader orders(argv[1], jq::Input::Orders);
        jq::Reader trades(argv[2], jq::Input::Trades);
        Totals totals;
        if (trace != Trace::None) {
            std::cout << "SecurityID,channelNo,sequenceNo,ApplSeqNum,clockAtArrival,TransactTime,";
            if (trace == Trace::Orders) {
                std::cout << "Side,OrdType,Price_e4,OrderQty\n";
            } else {
                std::cout << "ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice_e4,TradeQty,"
                             "trades,volume_shares,turnover_yuan\n";
            }
        }
        inspect(orders, totals, trace);
        inspect(trades, totals, trace);
        if (trace != Trace::None && !std::cout.flush()) throw std::runtime_error("trace write error");
        auto& summary = trace != Trace::None ? std::cerr : std::cout;
        summary << "orders=" << totals.orders << " trades=" << totals.trades
                << " cancels=" << totals.cancels << " volume_shares=" << totals.volume
                << " turnover_yuan=";
        write_yuan(summary, totals.turnover_e4);
        summary << '\n';
        if (!summary.flush()) throw std::runtime_error("summary write error");
    } catch (const std::exception& error) {
        std::cerr << "jq_inspect: " << error.what() << '\n';
        return 1;
    }
}
