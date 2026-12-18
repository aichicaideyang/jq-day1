#include "jq/csv.hpp"
#include "jq/matching_engine.hpp"
#include "jq/snapshot.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace {

void print_side(const char* name, const auto& side) {
    std::cerr << name << " (price_raw x shares):";
    std::size_t i = 0;
    for (const auto& [price, level] : side.levels()) {
        std::cerr << ' ' << price << 'x' << level.total_qty;
        if (++i == jq::depth) break;
    }
    if (side.empty()) std::cerr << " empty";
    std::cerr << '\n';
}

void print_event(const jq::Order& order) {
    std::cerr << "Order Side=" << static_cast<char>(order.Side)
              << " OrderType=" << static_cast<char>(order.OrderType)
              << " Price=" << order.Price << " OrderQty=" << order.OrderQty;
}

void print_event(const jq::Trade& trade) {
    std::cerr << "Trade ExecType=" << static_cast<char>(trade.ExecType)
              << " BidApplSeqNum=" << trade.BidApplSeqNum
              << " OfferApplSeqNum=" << trade.OfferApplSeqNum
              << " TradePrice=" << trade.TradePrice << " TradeQty=" << trade.TradeQty;
}

bool snapshot_trigger(const jq::Order& order) {
    return jq::is_continuous(order.TransactTime);
}

bool snapshot_trigger(const jq::Trade& trade) {
    return jq::is_continuous(trade.TransactTime) &&
           trade.ExecType == jq::ExecutionType::Cancel;
}

int replay(const char* orders, const char* trades, const char* output, jq::MarketMode mode) {
    jq::EventReader reader(orders, trades);
    namespace fs = std::filesystem;
    if (fs::exists(output) && (fs::equivalent(output, orders) || fs::equivalent(output, trades)))
        throw std::invalid_argument("snapshot path must differ from the input files");

    std::ofstream out(output, std::ios::binary);
    if (!out) throw std::runtime_error(std::string(output) + ": cannot open output");
    out.exceptions(std::ios::badbit | std::ios::failbit);
    jq::write_header(out);

    jq::MatchingEngine engine(mode);
    std::uint64_t events = 0, snapshots = 0;
    jq::SecurityId security = 0;

    try {
        while (auto event = reader.next()) {
            std::visit([&](const auto& msg) {
                if (events == 0) security = msg.SecurityID;
                try {
                    if (msg.SecurityID != security)
                        throw std::invalid_argument("expected a single SecurityID");
                    engine.process(msg);
                } catch (const std::exception&) {
                    print_event(msg);
                    std::cerr << "\n  clockAtArrival=" << msg.clockAtArrival
                              << " ApplSeqNum=" << msg.ApplSeqNum
                              << " TransactTime=" << msg.TransactTime
                              << " sequenceNo=" << msg.sequenceNo << '\n';
                    throw;
                }

                ++events;
                if (snapshot_trigger(msg)) {
                    jq::write_snapshot(out, jq::make_snapshot(msg, engine.book(), engine.stats()));
                    ++snapshots;
                }
            }, *event);
        }
        engine.finish();
    } catch (const std::exception& error) {
        std::cerr << "reconstruct: " << error.what() << '\n';
        print_side("bids", engine.book().bids);
        print_side("asks", engine.book().asks);
        std::cerr << "Incomplete output: " << output << " snapshots=" << snapshots << '\n';
        return 1;
    }

    out.close();
    const auto& stats = engine.stats();
    std::cout << "events=" << events << " snapshots=" << snapshots
              << " trades=" << stats.nts << " volume_shares=" << stats.cvl << " turnover_yuan=";
    jq::write_yuan(std::cout, stats.cto);
    std::cout << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const bool opposite_best = argc == 5 && std::string_view(argv[4]) == "--market-opposite-best";
    const bool sweep = argc == 5 && std::string_view(argv[4]) == "--market-sweep";
    if (argc != 4 && !opposite_best && !sweep) {
        std::cerr << "usage: reconstruct ORDER.csv TRADE.csv SNAPSHOT.csv "
                     "[--market-sweep|--market-opposite-best]\n";
        return 2;
    }
    try {
        std::ios::sync_with_stdio(false);
        return replay(argv[1], argv[2], argv[3],
                      opposite_best ? jq::MarketMode::OppositeBest : jq::MarketMode::Sweep);
    } catch (const std::exception& error) {
        std::cerr << "reconstruct: " << error.what() << '\n';
        return 1;
    }
}
