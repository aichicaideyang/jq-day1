#include "jq/snapshot.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace jq;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Order order(Seq seq, Side side, OrderType type, Price price, Qty qty) {
    return {seq, 1000 + static_cast<std::int64_t>(seq), 1, 300001, 93'000'000 + seq,
            100 + seq, side, type, price, qty};
}

Trade report(Seq seq, OrderId buy, OrderId sell, Price price, Qty qty) {
    const auto type = buy && sell ? ExecutionType::Trade : ExecutionType::Cancel;
    return {seq, 1000 + static_cast<std::int64_t>(seq), 1, 300001, 93'000'000 + seq,
            100 + seq, type, buy, sell, price, qty, price * qty};
}

void buy_across_fifo_orders() {
    MatchingEngine engine;
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 100000, 300));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    const auto buy = order(3, Side::Buy, OrderType::Market, 0, 250);
    engine.process(buy);

    // Check the callback before sending any reports. Final CSV rows alone cannot prove timing.
    check(snapshots.size() == 1, "expected an immediate market buy snapshot");
    const auto& s = snapshots.front();
    check(s.sno == buy.sequenceNo && s.asn == buy.ApplSeqNum && s.caa == buy.clockAtArrival &&
          s.tst == buy.TransactTime && s.secid == buy.secid, "wrong snapshot source");
    check(s.nts == 2 && s.cvl == 250 && s.cto == 25000000 && s.as[0] == 150 &&
          s.ap[0] == 100000 && s.bs[0] == 0, "wrong FIFO fills or depth");

    engine.process(report(4, 103, 101, 100000, 100));
    engine.process(report(5, 103, 102, 100000, 150));
    engine.finish();
    check(snapshots.size() == 1 && engine.stats().nts == 2 && engine.stats().cvl == 250 &&
          engine.stats().cto == 25000000 && !engine.book().asks.empty() &&
          engine.book().asks.best_order().OrderQty == 150,
          "confirmations must not apply fills twice");
}

void sell_exact_level_and_thaw() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Buy, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Buy, OrderType::Limit, 99000, 50));
    engine.process(order(3, Side::Sell, OrderType::Limit, 97100, 50));
    check(engine.stats().nts == 0 && engine.book().asks.empty(), "expected frozen sell");
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(4, Side::Sell, OrderType::Market, 99500, 100));
    check(snapshots.size() == 1, "expected an immediate market sell snapshot");
    const auto& s = snapshots.front();
    check(s.sno == 4 && s.nts == 2 && s.cvl == 150 && s.cto == 14950000 &&
          s.lpr == 99000 && s.bs[0] == 0 && s.as[0] == 0, "missing thaw in sell snapshot");
    engine.process(report(5, 101, 104, 100000, 100));
    engine.process(report(6, 102, 103, 99000, 50));
    engine.finish();
    check(snapshots.size() == 1 && engine.stats().nts == 2, "duplicate thaw or snapshot");
}

void wait_for_reports() {
    MatchingEngine engine;
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 101000, 200));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(3, Side::Buy, OrderType::Market, 99000, 100));
    check(snapshots.empty() && engine.stats().nts == 0, "buy price below best ask");
    engine.process(report(4, 103, 0, 0, 100));
    check(snapshots.size() == 1 && snapshots.back().sno == 4, "expected cancel snapshot");

    engine.process(order(5, Side::Buy, OrderType::Market, 0, 150));
    check(snapshots.size() == 1 && engine.stats().nts == 0, "must not predict a sweep");
    engine.process(report(6, 105, 101, 100000, 100));
    check(snapshots.size() == 1, "partial fill emitted a snapshot");
    engine.process(report(7, 105, 102, 101000, 50));
    engine.finish();
    check(snapshots.size() == 2 && snapshots.back().sno == 5 && snapshots.back().cvl == 150,
          "wrong reported market snapshot");
}

void empty_opposite_side() {
    MatchingEngine engine;
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(1, Side::Sell, OrderType::Market, 0, 100));
    check(snapshots.empty() && engine.book().asks.empty(), "no bid to match");
    engine.process(report(2, 0, 101, 0, 100));
    engine.finish();
    check(snapshots.size() == 1 && snapshots.front().sno == 2 && snapshots.front().nts == 0,
          "expected only the cancellation snapshot");
}
} // namespace

int main() {
    try {
        buy_across_fifo_orders();
        sell_exact_level_and_thaw();
        wait_for_reports();
        empty_opposite_side();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
