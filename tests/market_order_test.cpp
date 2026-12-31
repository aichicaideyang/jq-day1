#include "jq/snapshot.hpp"

#include <iostream>
#include <stdexcept>
#include <string_view>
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

Trade report_at(Seq seq, std::uint64_t transact_time, OrderId buy, OrderId sell,
               Price price, Qty qty) {
    const auto type = buy && sell ? ExecutionType::Trade : ExecutionType::Cancel;
    return {seq, 1000 + static_cast<std::int64_t>(seq), 1, 300001, transact_time,
            100 + seq, type, buy, sell, price, qty, price * qty};
}

Trade report(Seq seq, OrderId buy, OrderId sell, Price price, Qty qty) {
    return report_at(seq, 93'000'000 + seq, buy, sell, price, qty);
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

void buy_after_first_cross() {
    MatchingEngine engine;
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 40));
    engine.process(order(2, Side::Sell, OrderType::Limit, 100000, 60));
    engine.process(order(3, Side::Sell, OrderType::Limit, 100100, 40));
    engine.process(order(4, Side::Sell, OrderType::Limit, 100100, 60));
    engine.process(order(5, Side::Sell, OrderType::Limit, 100200, 100));
    engine.process(order(6, Side::Sell, OrderType::Limit, 100300, 100));
    engine.process(order(7, Side::Sell, OrderType::Limit, 100400, 200));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    const auto buy = order(8, Side::Buy, OrderType::Market, 0, 500);
    engine.process(buy);
    engine.process(report(9, 108, 101, 100000, 40));
    engine.process(report(10, 108, 102, 100000, 60));
    check(snapshots.empty() && engine.stats().nts == 0, "still at the initial best");

    // The first trade at the second price rules out an opposite-best order.
    engine.process(report(11, 108, 103, 100100, 40));
    check(snapshots.size() == 1, "expected a snapshot on the first cross");
    const auto& s = snapshots.front();
    check(s.sno == buy.sequenceNo && s.asn == buy.ApplSeqNum && s.caa == buy.clockAtArrival &&
          s.tst == buy.TransactTime && s.secid == buy.secid, "cross used trade metadata");
    check(s.nts == 7 && s.cvl == 500 && s.cto == 50100000 && s.lpr == 100400 &&
          s.ap[0] == 100400 && s.as[0] == 100 && s.bs[0] == 0, "wrong five-level fill");
    engine.process(report(12, 108, 104, 100100, 60));
    engine.process(report(13, 108, 105, 100200, 100));
    engine.process(report(14, 108, 106, 100300, 100));
    engine.process(report(15, 108, 107, 100400, 100));
    engine.finish();
    check(snapshots.size() == 1 && engine.stats().nts == 7 && engine.stats().cvl == 500 &&
          engine.stats().cto == 50100000, "cross confirmations counted twice");
}

void sell_after_cross_with_thaw_and_cancel() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Buy, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Buy, OrderType::Limit, 99900, 100));
    engine.process(order(3, Side::Buy, OrderType::Limit, 99800, 100));
    engine.process(order(4, Side::Buy, OrderType::Limit, 99000, 50));
    engine.process(order(5, Side::Buy, OrderType::Limit, 98000, 70));
    engine.process(order(6, Side::Sell, OrderType::Limit, 97100, 50));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(7, Side::Sell, OrderType::Market, 99800, 300));
    engine.process(report(8, 101, 107, 100000, 100));
    engine.process(report(9, 102, 107, 99900, 100));
    check(snapshots.size() == 1 && snapshots[0].sno == 7 && snapshots[0].nts == 4 &&
          snapshots[0].cvl == 350 && snapshots[0].cto == 34920000 && snapshots[0].lpr == 99000 &&
          snapshots[0].bs[0] == 70, "expected market snapshot including thaw");
    engine.process(report(10, 105, 0, 0, 70));
    check(snapshots.size() == 2 && snapshots[1].sno == 10 && snapshots[1].bs[0] == 0,
          "cancel must not wait for outstanding confirmations");
    engine.process(report(11, 103, 107, 99800, 100));
    engine.process(report(12, 104, 106, 99000, 50));
    engine.finish();
    check(snapshots.size() == 2 && engine.stats().nts == 4, "duplicate cross or thaw");
}

void unrelated_cancel_ends_market() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 101000, 200));
    engine.process(order(3, Side::Buy, OrderType::Limit, 103000, 250));  // Frozen.
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(4, Side::Buy, OrderType::Market, 0, 300));
    engine.process(report(5, 104, 101, 100000, 100));
    check(snapshots.empty(), "still waiting at the initial best");

    // Ending 104's aggressive phase rests 200 shares and lets 103 thaw.
    // Only after 103 trades against 102 can its last 50 shares be cancelled.
    const auto cancel = report(6, 103, 0, 0, 50);
    engine.process(cancel);
    check(snapshots.size() == 1 && snapshots[0].sno == cancel.sequenceNo &&
          snapshots[0].asn == cancel.ApplSeqNum && snapshots[0].caa == cancel.clockAtArrival &&
          snapshots[0].nts == 2 && snapshots[0].cvl == 300 && snapshots[0].ap[0] == 0 &&
          snapshots[0].bp[0] == 100000 && snapshots[0].bs[0] == 200,
          "unrelated cancel must settle the market order and thaw before cancellation");
    engine.process(report(7, 103, 102, 101000, 200));
    engine.process(report(8, 104, 0, 0, 200));
    engine.finish();
    check(snapshots.size() == 2 && snapshots[1].sno == 8 && snapshots[1].bs[0] == 0 &&
          snapshots[1].nts == 2, "market remainder must be cancellable under its original ID");
}

void unrelated_cancel_without_market_fills() {
    MatchingEngine engine;
    engine.process(order(1, Side::Buy, OrderType::Limit, 100000, 100));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    engine.process(order(2, Side::Buy, OrderType::Market, 0, 300));
    engine.process(report(3, 101, 0, 0, 100));
    check(snapshots.size() == 1 && snapshots[0].sno == 3 && snapshots[0].nts == 0 &&
          engine.book().bids.empty(), "unfilled market order blocked the cancel");
    engine.finish();
}

void cyb_trade_before_cancel_recovers_immediately() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 101000, 200));
    engine.process(order(3, Side::Buy, OrderType::Limit, 103000, 250));  // Frozen.

    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    const auto first_trade = report_at(4, 93'000'000, 103, 102, 101000, 200);
    try {
        engine.process(first_trade);
    } catch (const TradeMismatch&) {
        check(engine.recover_cyb_trade_before_cancel(first_trade),
              "expected CYB recovery for a frozen-order trade");
    }
    check(snapshots.size() == 1 && snapshots.front().sno == first_trade.sequenceNo &&
          snapshots.front().asn == first_trade.ApplSeqNum &&
          snapshots.front().caa == first_trade.clockAtArrival &&
          snapshots.front().nts == 1 && snapshots.front().cvl == 200 &&
          snapshots.front().cto == 20200000 && engine.book().asks.empty() &&
          engine.book().bids.best_price() == 103000 &&
          engine.book().bids.best_order().OrderQty == 50,
          "early CYB snapshot did not include the inferred cancel and thaw");

    engine.process(report_at(5, 93'000'000, 0, 101, 0, 100));
    check(snapshots.size() == 1 && engine.stats().nts == 1 && engine.stats().cvl == 200,
          "actual cancellation must only acknowledge the recovery");
    engine.finish();
}

void cyb_recovery_requires_cancel() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 101000, 200));
    engine.process(order(3, Side::Buy, OrderType::Limit, 103000, 250));
    const auto first_trade = report_at(4, 93'000'000, 103, 102, 101000, 200);
    try {
        engine.process(first_trade);
    } catch (const TradeMismatch&) {
        check(engine.recover_cyb_trade_before_cancel(first_trade),
              "expected CYB recovery before missing-cancel check");
    }
    try {
        engine.finish();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("missing CYB cancellation was accepted");
}

void cyb_recovery_rejects_a_deeper_trade() {
    MatchingEngine engine;
    engine.enable_price_cage();
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 101000, 100));
    engine.process(order(3, Side::Sell, OrderType::Limit, 102000, 100));
    engine.process(order(4, Side::Buy, OrderType::Limit, 103000, 100));
    const auto deeper_trade = report_at(5, 93'000'000, 104, 103, 102000, 100);
    try {
        engine.process(deeper_trade);
    } catch (const TradeMismatch&) {
        check(!engine.recover_cyb_trade_before_cancel(deeper_trade),
              "a single best-price cancellation must not infer a deeper trade");
        engine.finish();
        return;
    }
    throw std::runtime_error("deeper trade was accepted without the adjacent cancellation");
}

void cross_then_cancel(Price price, Seq filled_levels) {
    MatchingEngine engine;
    for (Seq i = 0; i < 6; ++i)
        engine.process(order(i + 1, Side::Sell, OrderType::Limit, 100000 + 100 * static_cast<Price>(i), 100));
    std::vector<Snapshot> snapshots;
    engine.set_snapshot_sink([&](const Snapshot& s) { snapshots.push_back(s); });
    const Qty filled = 100 * static_cast<Qty>(filled_levels);
    engine.process(order(7, Side::Buy, OrderType::Market, price, filled + 100));
    for (Seq i = 0; i < filled_levels; ++i)
        engine.process(report(i + 8, 107, i + 101, 100000 + 100 * static_cast<Price>(i), 100));
    check(snapshots.empty() && engine.stats().nts == 0, "swept past price or fifth level");
    engine.process(report(8 + filled_levels, 107, 0, 0, 100));
    engine.finish();
    check(snapshots.size() == 1 && snapshots.front().sno == 8 + filled_levels &&
          snapshots.front().cvl == filled && snapshots.front().as[0] == 100,
          "expected only the remainder cancellation snapshot");
}

void reject_cross_out_of_fifo_order() {
    MatchingEngine engine;
    engine.process(order(1, Side::Sell, OrderType::Limit, 100000, 100));
    engine.process(order(2, Side::Sell, OrderType::Limit, 100100, 100));
    engine.process(order(3, Side::Sell, OrderType::Limit, 100100, 100));
    engine.process(order(4, Side::Buy, OrderType::Market, 0, 300));
    engine.process(report(5, 104, 101, 100000, 100));
    try {
        engine.process(report(6, 104, 103, 100100, 100));  // Skips order 102.
    } catch (const std::runtime_error& e) {
        check(std::string_view(e.what()).starts_with("market trade mismatch") &&
              engine.stats().nts == 0 && !engine.book().asks.empty() &&
              engine.book().asks.best_order().ApplSeqNum == 101,
              "cross must validate all reports before changing the book");
        return;
    }
    throw std::runtime_error("accepted a cross out of FIFO order");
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
        buy_after_first_cross();
        sell_after_cross_with_thaw_and_cancel();
        unrelated_cancel_ends_market();
        unrelated_cancel_without_market_fills();
        cyb_trade_before_cancel_recovers_immediately();
        cyb_recovery_requires_cancel();
        cyb_recovery_rejects_a_deeper_trade();
        cross_then_cancel(0, 5);
        cross_then_cancel(100100, 2);
        reject_cross_out_of_fifo_order();
        wait_for_reports();
        empty_opposite_side();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
