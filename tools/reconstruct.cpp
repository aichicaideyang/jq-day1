#include "jq/csv.hpp"
#include "jq/matching_engine.hpp"
#include "jq/snapshot.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace {

namespace fs = std::filesystem;

int usage() {
    std::cerr << "usage: reconstruct ORDER.csv TRADE.csv SNAPSHOT.csv "
                 "[--market-sweep|--market-opposite-best] [--cyb-freezing] "
                 "[--trace-internal-trades PATH]\n";
    return 2;
}

bool same_file(const fs::path& first, const fs::path& second) {
    if (fs::exists(first) && fs::exists(second)) return fs::equivalent(first, second);
    return fs::weakly_canonical(fs::absolute(first)) == fs::weakly_canonical(fs::absolute(second));
}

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

void write_fill_trace(std::ostream& out, const jq::Fill& fill, const jq::TradeStats& stats) {
    out << 'F' << ',' << fill.buy_id << ',' << fill.sell_id << ',' << fill.price << ','
        << fill.qty << ',' << fill.incoming_id << ',' << fill.incoming_caa << ','
        << stats.nts << ',' << stats.cvl << ',';
    jq::write_yuan(out, stats.cto);
    out << '\n';
}

int replay(const char* orders, const char* trades, const char* output,
           const char* fill_trace, jq::MarketMode mode, bool cyb_freezing) {
    jq::EventReader reader(orders, trades);
    if (same_file(output, orders) || same_file(output, trades))
        throw std::invalid_argument("snapshot path must differ from the input files");
    if (fill_trace && (same_file(fill_trace, orders) || same_file(fill_trace, trades)))
        throw std::invalid_argument("internal trade trace path must differ from the input files");
    if (fill_trace && same_file(fill_trace, output))
        throw std::invalid_argument("internal trade trace path must differ from the snapshot path");

    std::ofstream out(output, std::ios::binary);
    if (!out) throw std::runtime_error(std::string(output) + ": cannot open output");
    out.exceptions(std::ios::badbit | std::ios::failbit);
    jq::write_header(out);

    std::ofstream fills;
    if (fill_trace) {
        // Opening the snapshot can resolve formerly dangling symlinks.
        if (fs::exists(fill_trace) && fs::equivalent(fill_trace, output))
            throw std::invalid_argument("internal trade trace path must differ from the snapshot path");
        fills.open(fill_trace, std::ios::binary);
        if (!fills) throw std::runtime_error(std::string(fill_trace) + ": cannot open output");
        fills.exceptions(std::ios::badbit | std::ios::failbit);
        fills << "ExecType,BidApplSeqNum,OfferApplSeqNum,TradePrice,TradeQty,"
                 "OrderApplSeqNum,OrderClockAtArrival,nts,cvl,cto\n";
    }

    jq::MatchingEngine engine(mode);
    if (cyb_freezing) engine.enable_price_cage();
    if (const auto secid = reader.first_trade_secid())
        engine.set_snapshot_secid(*secid);
    if (fill_trace) {
        engine.set_fill_sink([&fills](const jq::Fill& fill, const jq::TradeStats& stats) {
            write_fill_trace(fills, fill, stats);
        });
    }
    std::uint64_t events = 0, snapshots = 0;
    std::optional<jq::SecurityId> security = reader.first_trade_secid();
    std::optional<std::uint64_t> active_transact_time;
    std::vector<jq::Trade> deferred_trades;
    std::optional<jq::Trade> deferred_anchor;
    std::vector<jq::Seq> deferred_cancel_sequences;
    std::string deferred_error;
    std::uint64_t deferred_initial_trades = 0;
    std::vector<jq::Snapshot> held_snapshots;
    bool hold_snapshots = false;

    const auto write_snapshot = [&](const jq::Snapshot& snapshot) {
        jq::write_snapshot(out, snapshot);
        ++snapshots;
    };
    engine.set_snapshot_sink([&](const jq::Snapshot& snapshot) {
        if (hold_snapshots)
            held_snapshots.push_back(snapshot);
        else
            write_snapshot(snapshot);
    });

    try {
        const auto flush_deferred_trades = [&]() {
            if (deferred_trades.empty()) return;
            const auto has_release_snapshot = [&]() {
                for (const auto& snapshot : held_snapshots) {
                    if (snapshot.nts > deferred_initial_trades &&
                        std::ranges::find(deferred_cancel_sequences, snapshot.sno) !=
                            deferred_cancel_sequences.end()) {
                        return true;
                    }
                }
                return false;
            };
            if (deferred_cancel_sequences.empty() || !has_release_snapshot())
                throw std::runtime_error(deferred_error);

            for (const auto& trade : deferred_trades) {
                try {
                    engine.process(trade);
                } catch (const jq::TradeMismatch& error) {
                    throw std::runtime_error(error.what());
                }
            }

            bool anchor_applied = false;
            for (auto snapshot : held_snapshots) {
                if (!anchor_applied && deferred_anchor &&
                    std::ranges::find(deferred_cancel_sequences, snapshot.sno) !=
                        deferred_cancel_sequences.end() &&
                    snapshot.nts > deferred_initial_trades) {
                    snapshot.caa = deferred_anchor->clockAtArrival;
                    snapshot.sno = deferred_anchor->sequenceNo;
                    snapshot.asn = deferred_anchor->ApplSeqNum;
                    snapshot.tst = deferred_anchor->TransactTime;
                    anchor_applied = true;
                }
                write_snapshot(snapshot);
            }

            deferred_trades.clear();
            deferred_anchor.reset();
            deferred_cancel_sequences.clear();
            deferred_error.clear();
            deferred_initial_trades = 0;
            held_snapshots.clear();
            hold_snapshots = false;
        };

        while (auto event = reader.next()) {
            const auto event_transact_time = std::visit(
                [](const auto& message) { return message.TransactTime; }, *event);
            if (active_transact_time && event_transact_time != *active_transact_time)
                flush_deferred_trades();
            active_transact_time = event_transact_time;

            std::visit([&](const auto& msg) {
                if (!security) security = msg.secid;
                try {
                    if (msg.secid != *security)
                        throw std::invalid_argument("expected a single secid");
                    if constexpr (std::is_same_v<std::decay_t<decltype(msg)>, jq::Order>) {
                        const bool predict = mode != jq::MarketMode::Reported &&
                                             msg.OrderType == jq::OrderType::Market;
                        engine.process(msg, predict ? std::get_if<jq::Trade>(reader.peek()) : nullptr);
                    } else {
                        if (!deferred_trades.empty() && msg.ExecType == jq::ExecutionType::Trade) {
                            deferred_trades.push_back(msg);
                        } else {
                            try {
                                engine.process(msg);
                            } catch (const jq::TradeMismatch& mismatch) {
                                if (!cyb_freezing || !jq::is_continuous(msg.TransactTime))
                                    throw;
                                const bool first_deferred_trade = deferred_trades.empty();
                                deferred_trades.push_back(msg);
                                if (first_deferred_trade) {
                                    deferred_anchor = msg;
                                    deferred_error = mismatch.what();
                                    deferred_initial_trades = engine.stats().nts;
                                }
                                hold_snapshots = true;
                            }
                            if (!deferred_trades.empty() &&
                                msg.ExecType == jq::ExecutionType::Cancel) {
                                deferred_cancel_sequences.push_back(msg.sequenceNo);
                            }
                        }
                    }
                } catch (const std::exception&) {
                    print_event(msg);
                    std::cerr << "\n  clockAtArrival=" << msg.clockAtArrival
                              << " ApplSeqNum=" << msg.ApplSeqNum
                              << " TransactTime=" << msg.TransactTime
                              << " sequenceNo=" << msg.sequenceNo << '\n';
                    throw;
                }

                ++events;
            }, *event);
        }
        flush_deferred_trades();
        engine.finish();
    } catch (const std::exception& error) {
        std::cerr << "reconstruct: " << error.what() << '\n';
        print_side("bids", engine.book().bids);
        print_side("asks", engine.book().asks);
        std::cerr << "Incomplete output: " << output << " snapshots=" << snapshots << '\n';
        if (fill_trace) std::cerr << "Partial internal trade trace: " << fill_trace << '\n';
        return 1;
    }

    out.close();
    if (fill_trace) fills.close();
    const auto& stats = engine.stats();
    std::cout << "events=" << events << " snapshots=" << snapshots
              << " trades=" << stats.nts << " volume_shares=" << stats.cvl << " turnover_yuan=";
    jq::write_yuan(std::cout, stats.cto);
    std::cout << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) return usage();

    jq::MarketMode mode = jq::MarketMode::Reported;
    bool mode_set = false;
    bool cyb_freezing = false;
    const char* fill_trace = nullptr;
    for (int i = 4; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (!mode_set && (argument == "--market-sweep" || argument == "--market-opposite-best")) {
            mode = argument == "--market-sweep" ? jq::MarketMode::Sweep : jq::MarketMode::OppositeBest;
            mode_set = true;
        } else if (argument == "--trace-internal-trades" && !fill_trace && i + 1 < argc &&
                   !std::string_view(argv[i + 1]).empty() &&
                   !std::string_view(argv[i + 1]).starts_with("--")) {
            fill_trace = argv[++i];
        } else if (argument == "--cyb-freezing" && !cyb_freezing) {
            cyb_freezing = true;
        } else {
            return usage();
        }
    }
    try {
        std::ios::sync_with_stdio(false);
        return replay(argv[1], argv[2], argv[3], fill_trace, mode, cyb_freezing);
    } catch (const std::exception& error) {
        std::cerr << "reconstruct: " << error.what() << '\n';
        return 1;
    }
}
