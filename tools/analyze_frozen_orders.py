#!/usr/bin/env python3
"""Analyze frozen-order counts and thaw directions for a CYB replay."""

import argparse
import csv
import sys
from collections import OrderedDict
from dataclasses import dataclass, field


MORNING_START = 93_000_000
MORNING_END = 113_000_000
AFTERNOON_START = 130_000_000
AFTERNOON_END = 145_700_000
DEFAULT_TICK_SIZE = 100


def is_continuous(transact_time):
    return (
        MORNING_START <= transact_time < MORNING_END
        or AFTERNOON_START <= transact_time < AFTERNOON_END
    )


def parse_integer(value, field, path, line, allow_empty=False):
    if allow_empty and value == "":
        return 0
    if value is None or not value.isascii() or not value.isdigit():
        raise ValueError(f"{path}:{line}: invalid {field} {value!r}")
    return int(value)


@dataclass
class Order:
    sequence_no: int
    clock_at_arrival: int
    transact_time: int
    appl_seq_num: int
    side: str
    order_type: str
    price: int
    qty: int


@dataclass
class Trade:
    sequence_no: int
    clock_at_arrival: int
    transact_time: int
    appl_seq_num: int
    exec_type: str
    bid_appl_seq_num: int
    offer_appl_seq_num: int
    trade_price: int
    trade_qty: int


@dataclass
class Event:
    kind: str
    secid: int
    message: object


@dataclass
class PendingMarket:
    order: Order
    initial_best: int
    filled_qty: int = 0
    fills: list = field(default_factory=list)
    deferred_cancels: list = field(default_factory=list)


class BookSide:
    def __init__(self, side):
        self.side = side
        self.levels = {}
        self.orders = {}

    def empty(self):
        return not self.orders

    def best_price(self):
        if not self.levels:
            return 0
        return max(self.levels) if self.side == "1" else min(self.levels)

    def best_order(self):
        price = self.best_price()
        return next(iter(self.levels[price].values()))

    def add(self, order):
        if order.appl_seq_num in self.orders:
            raise ValueError(f"duplicate active order {order.appl_seq_num}")
        queue = self.levels.setdefault(order.price, OrderedDict())
        queue[order.appl_seq_num] = order
        self.orders[order.appl_seq_num] = order

    def reduce(self, order_id, qty):
        order = self.orders.get(order_id)
        if order is None:
            raise ValueError(f"unknown active order {order_id}")
        if qty <= 0 or qty > order.qty:
            raise ValueError(
                f"invalid reduction for order {order_id}: {qty}, remaining {order.qty}"
            )
        order.qty -= qty
        if order.qty == 0:
            queue = self.levels[order.price]
            del queue[order_id]
            del self.orders[order_id]
            if not queue:
                del self.levels[order.price]


def round_ratio_to_tick(base, numerator, tick_size):
    denominator = 100 * tick_size
    scaled = base * numerator
    quotient, remainder = divmod(scaled, denominator)
    rounded = quotient + (1 if remainder * 2 >= denominator else 0)
    return rounded * tick_size


class Replay:
    def __init__(self, tick_size):
        self.tick_size = tick_size
        self.bids = BookSide("1")
        self.asks = BookSide("2")
        self.stats_last_price = 0
        self.stats_trades = 0
        self.pending_market = None
        self.cancelled_bids = {}
        self.cancelled_asks = {}
        self.frozen = {}
        self.thaw_batches = []
        self.peak = None

    def side(self, side):
        return self.bids if side == "1" else self.asks

    def opposite(self, side):
        return self.asks if side == "1" else self.bids

    def current_base(self, side):
        if side == "1":
            base = self.asks.best_price() or self.bids.best_price()
        else:
            base = self.bids.best_price() or self.asks.best_price()
        return base or self.stats_last_price

    def outside_price_cage(self, order):
        if order.order_type != "2" or not is_continuous(order.transact_time):
            return False
        base = self.current_base(order.side)
        if base <= 0:
            return False
        upper_by_percent = round_ratio_to_tick(base, 102, self.tick_size)
        lower_by_percent = round_ratio_to_tick(base, 98, self.tick_size)
        upper = max(upper_by_percent, base + self.tick_size)
        lower = max(0, min(lower_by_percent, base - self.tick_size))
        return order.price > upper if order.side == "1" else order.price < lower

    def observe(self, event, phase):
        count = len(self.frozen)
        buy_count = sum(order.side == "1" for order in self.frozen.values())
        sell_count = count - buy_count
        current = {
            "sequenceNo": event.message.sequence_no,
            "event_type": event.kind,
            "clockAtArrival": event.message.clock_at_arrival,
            "TransactTime": event.message.transact_time,
            "phase": phase,
            "frozen_orders": count,
            "frozen_buys": buy_count,
            "frozen_sells": sell_count,
        }
        if self.peak is None or count > self.peak["frozen_orders"]:
            self.peak = current

    def freeze(self, order):
        if order.appl_seq_num in self.frozen:
            raise ValueError(f"duplicate frozen order {order.appl_seq_num}")
        self.frozen[order.appl_seq_num] = order

    def thaw_precedes(self, candidate, current):
        if candidate.side != current.side:
            return candidate.sequence_no < current.sequence_no
        if candidate.price != current.price:
            if candidate.side == "1":
                return candidate.price > current.price
            return candidate.price < current.price
        return candidate.sequence_no < current.sequence_no

    def record_thaw_batch(self, event, orders):
        if not orders:
            return
        sides = sorted({"buy" if order.side == "1" else "sell" for order in orders})
        self.thaw_batches.append(
            {
                "sequenceNo": event.message.sequence_no,
                "event_type": event.kind,
                "clockAtArrival": event.message.clock_at_arrival,
                "TransactTime": event.message.transact_time,
                "thawed_count": len(orders),
                "thawed_side": "+".join(sides),
                "thawed_order_ids": "|".join(
                    str(order.appl_seq_num) for order in orders
                ),
                "thawed_prices": "|".join(str(order.price) for order in orders),
                "thawed_sequenceNos": "|".join(
                    str(order.sequence_no) for order in orders
                ),
                "frozen_after": len(self.frozen),
                "frozen_buys_after": sum(
                    order.side == "1" for order in self.frozen.values()
                ),
                "frozen_sells_after": sum(
                    order.side == "2" for order in self.frozen.values()
                ),
            }
        )

    def release_frozen(self, event):
        thawed = []
        while True:
            selected_id = None
            selected = None
            for order_id, order in self.frozen.items():
                if self.outside_price_cage(order):
                    continue
                if selected is None or self.thaw_precedes(order, selected):
                    selected_id = order_id
                    selected = order
            if selected is None:
                break
            del self.frozen[selected_id]
            self.match(selected)
            thawed.append(selected)
        self.record_thaw_batch(event, thawed)

    def record_fill(self, price, qty):
        self.stats_trades += 1
        self.stats_last_price = price

    def crosses(self, order, resting_price):
        return (
            resting_price <= order.price
            if order.side == "1"
            else resting_price >= order.price
        )

    def match(self, order):
        own = self.side(order.side)
        opposite = self.opposite(order.side)
        while order.qty > 0 and not opposite.empty():
            resting = opposite.best_order()
            if not self.crosses(order, resting.price):
                break
            qty = min(order.qty, resting.qty)
            order.qty -= qty
            opposite.reduce(resting.appl_seq_num, qty)
            self.record_fill(resting.price, qty)
        if order.qty > 0:
            own.add(order)

    def expect_full_cancel(self, order):
        target = self.cancelled_bids if order.side == "1" else self.cancelled_asks
        target[order.appl_seq_num] = order.qty

    def submit(self, order):
        if not is_continuous(order.transact_time):
            if order.order_type == "1":
                return False
            self.side(order.side).add(order)
            return True

        if order.order_type == "1":
            opposite = self.opposite(order.side)
            self.pending_market = PendingMarket(order, opposite.best_price())
            return False
        if order.order_type == "U":
            own = self.side(order.side)
            if own.empty():
                self.expect_full_cancel(order)
                return True
            order.price = own.best_price()
        self.match(order)
        return True

    def finalize_market(self, event, cancelled=False, process_deferred=True):
        market = self.pending_market
        if market is None:
            return
        if market.fills:
            own = self.side(market.order.side)
            opposite = self.opposite(market.order.side)
            for trade in market.fills:
                order_id = (
                    trade.offer_appl_seq_num
                    if market.order.side == "1"
                    else trade.bid_appl_seq_num
                )
                opposite.reduce(order_id, trade.trade_qty)
                self.record_fill(trade.trade_price, trade.trade_qty)
            remaining = market.order.qty - market.filled_qty
            if not cancelled and remaining > 0:
                last_price = market.fills[-1].trade_price
                if last_price == market.initial_best and (
                    opposite.empty() or opposite.best_price() != market.initial_best
                ):
                    passive = Order(
                        market.order.sequence_no,
                        market.order.clock_at_arrival,
                        market.order.transact_time,
                        market.order.appl_seq_num,
                        market.order.side,
                        market.order.order_type,
                        market.initial_best,
                        remaining,
                    )
                    own.add(passive)
        deferred = list(market.deferred_cancels)
        self.pending_market = None
        if process_deferred:
            for cancel in deferred:
                self.process_trade(cancel[0], cancel[1])

    def process_order(self, event):
        self.finalize_market(event)
        self.release_frozen(event)
        order = event.message
        if self.outside_price_cage(order):
            self.freeze(order)
            self.observe(event, "after-freeze")
            return
        self.submit(order)
        self.release_frozen(event)
        self.observe(event, "after-order")

    def process_cancel(self, event, trade):
        order_id = trade.bid_appl_seq_num or trade.offer_appl_seq_num
        frozen = self.frozen.get(order_id)
        if frozen is not None:
            if trade.trade_qty != frozen.qty:
                raise ValueError(
                    f"frozen order cancellation quantity mismatch for {order_id}"
                )
            del self.frozen[order_id]
            self.observe(event, "after-frozen-cancel")
            return

        cancelled = self.cancelled_bids if trade.bid_appl_seq_num else self.cancelled_asks
        if order_id in cancelled:
            if cancelled[order_id] != trade.trade_qty:
                raise ValueError(f"automatic cancellation quantity mismatch for {order_id}")
            del cancelled[order_id]
            self.observe(event, "after-auto-cancel")
            return

        side = self.bids if trade.bid_appl_seq_num else self.asks
        previous_best = side.best_price()
        side.reduce(order_id, trade.trade_qty)
        if side.best_price() != previous_best:
            self.release_frozen(event)
        self.observe(event, "after-cancel")

    def references_pending(self, trade):
        market = self.pending_market
        if market is None:
            return False
        order_id = (
            trade.bid_appl_seq_num
            if market.order.side == "1"
            else trade.offer_appl_seq_num
        )
        return order_id == market.order.appl_seq_num

    def process_market_report(self, event, trade):
        market = self.pending_market
        remaining = market.order.qty - market.filled_qty
        if trade.exec_type == "4":
            if trade.trade_qty != remaining:
                raise ValueError("market cancellation quantity mismatch")
            self.finalize_market(event, cancelled=True)
            self.release_frozen(event)
            self.observe(event, "after-market-cancel")
            return
        if trade.trade_qty > remaining:
            raise ValueError("market trade exceeds remaining quantity")
        market.fills.append(trade)
        market.filled_qty += trade.trade_qty
        if market.filled_qty == market.order.qty:
            deferred = list(market.deferred_cancels)
            self.finalize_market(event, process_deferred=False)
            self.release_frozen(event)
            for cancel_event, cancel_trade in deferred:
                self.process_trade(cancel_event, cancel_trade)
        self.observe(event, "after-market-report")

    def process_trade(self, event, trade):
        if self.pending_market is not None:
            if (
                not is_continuous(trade.transact_time)
                or (
                    self.pending_market.order.transact_time < MORNING_END
                    and trade.transact_time >= AFTERNOON_START
                )
            ):
                self.finalize_market(event)
            elif self.references_pending(trade):
                self.process_market_report(event, trade)
                return
            elif trade.exec_type == "4":
                self.pending_market.deferred_cancels.append((event, trade))
                return

        if trade.exec_type == "4":
            self.process_cancel(event, trade)
            return
        if is_continuous(trade.transact_time):
            return

        self.bids.reduce(trade.bid_appl_seq_num, trade.trade_qty)
        self.asks.reduce(trade.offer_appl_seq_num, trade.trade_qty)
        self.record_fill(trade.trade_price, trade.trade_qty)
        self.observe(event, "after-auction-trade")

    def process(self, event):
        if event.kind == "Order":
            self.process_order(event)
        else:
            self.process_trade(event, event.message)


def read_events(path, kind):
    events = []
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None:
            raise ValueError(f"{path}: missing header")
        if kind == "Order":
            required = {
                "sequenceNo", "clockAtArrival", "TransactTime", "secid", "ApplSeqNum",
                "Side", "OrderType", "Price", "OrderQty",
            }
        else:
            required = {
                "sequenceNo", "clockAtArrival", "TransactTime", "secid", "ApplSeqNum",
                "ExecType", "BidApplSeqNum", "OfferApplSeqNum", "TradePrice", "TradeQty",
            }
        missing = required - set(reader.fieldnames)
        if missing:
            raise ValueError(f"{path}: missing {', '.join(sorted(missing))}")
        for line, row in enumerate(reader, 2):
            sequence_no = parse_integer(row["sequenceNo"], "sequenceNo", path, line)
            clock_at_arrival = parse_integer(
                row["clockAtArrival"], "clockAtArrival", path, line
            )
            transact_time = parse_integer(
                row["TransactTime"], "TransactTime", path, line
            )
            secid = parse_integer(row["secid"], "secid", path, line)
            appl_seq_num = parse_integer(
                row["ApplSeqNum"], "ApplSeqNum", path, line
            )
            if kind == "Order":
                events.append(
                    Event(
                        "Order",
                        secid,
                        Order(
                            sequence_no,
                            clock_at_arrival,
                            transact_time,
                            appl_seq_num,
                            row["Side"],
                            row["OrderType"],
                            parse_integer(row["Price"], "Price", path, line),
                            parse_integer(row["OrderQty"], "OrderQty", path, line),
                        ),
                    )
                )
            else:
                events.append(
                    Event(
                        "Trade",
                        secid,
                        Trade(
                            sequence_no,
                            clock_at_arrival,
                            transact_time,
                            appl_seq_num,
                            row["ExecType"],
                            parse_integer(
                                row["BidApplSeqNum"], "BidApplSeqNum", path, line, True
                            ),
                            parse_integer(
                                row["OfferApplSeqNum"], "OfferApplSeqNum", path, line, True
                            ),
                            parse_integer(row["TradePrice"], "TradePrice", path, line),
                            parse_integer(row["TradeQty"], "TradeQty", path, line),
                        ),
                    )
                )
    return events


def main():
    parser = argparse.ArgumentParser(
        description=(
            "Replay orders and trades with the CYB price cage and report frozen-order "
            "peaks and mixed-side thaw batches."
        )
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument(
        "--tick-size",
        type=int,
        default=DEFAULT_TICK_SIZE,
        help="raw price tick size, default 100 (0.01 yuan)",
    )
    parser.add_argument(
        "--details",
        metavar="DETAILS.csv",
        help="write one row for every thaw batch",
    )
    args = parser.parse_args()
    if args.tick_size <= 0:
        parser.error("--tick-size must be positive")

    try:
        events = read_events(args.orders, "Order") + read_events(args.trades, "Trade")
        events.sort(key=lambda event: event.message.sequence_no)
        for previous, current in zip(events, events[1:]):
            if previous.message.sequence_no == current.message.sequence_no:
                raise ValueError(
                    "duplicate sequenceNo " + str(current.message.sequence_no)
                )
        replay = Replay(args.tick_size)
        security = None
        for event in events:
            if security is None:
                security = event.secid
            elif event.secid != security:
                raise ValueError("input files contain more than one secid")
            replay.process(event)

        peak = replay.peak or {
            "sequenceNo": "",
            "event_type": "",
            "clockAtArrival": "",
            "TransactTime": "",
            "phase": "",
            "frozen_orders": 0,
            "frozen_buys": 0,
            "frozen_sells": 0,
        }
        mixed = [batch for batch in replay.thaw_batches if "+" in batch["thawed_side"]]
        single = len(replay.thaw_batches) - len(mixed)
        thaw_events = {}
        for batch in replay.thaw_batches:
            key = (batch["sequenceNo"], batch["event_type"])
            group = thaw_events.setdefault(
                key,
                {
                    "sequenceNo": batch["sequenceNo"],
                    "event_type": batch["event_type"],
                    "clockAtArrival": batch["clockAtArrival"],
                    "TransactTime": batch["TransactTime"],
                    "sides": set(),
                    "order_ids": [],
                },
            )
            group["sides"].update(batch["thawed_side"].split("+"))
            group["order_ids"].extend(batch["thawed_order_ids"].split("|"))
        mixed_events = [
            group for group in thaw_events.values() if len(group["sides"]) > 1
        ]
        thaw_times = {}
        for batch in replay.thaw_batches:
            key = batch["TransactTime"]
            group = thaw_times.setdefault(
                key,
                {
                    "TransactTime": key,
                    "sides": set(),
                    "order_ids": [],
                },
            )
            group["sides"].update(batch["thawed_side"].split("+"))
            group["order_ids"].extend(batch["thawed_order_ids"].split("|"))
        mixed_times = [group for group in thaw_times.values() if len(group["sides"]) > 1]
        print(f"events={len(events)}")
        print(f"frozen_peak={peak['frozen_orders']}")
        print(f"frozen_peak_buys={peak['frozen_buys']}")
        print(f"frozen_peak_sells={peak['frozen_sells']}")
        print(
            "frozen_peak_event="
            f"type={peak['event_type']} sequenceNo={peak['sequenceNo']} "
            f"clockAtArrival={peak['clockAtArrival']} "
            f"TransactTime={peak['TransactTime']} phase={peak['phase']}"
        )
        print(f"thaw_batches={len(replay.thaw_batches)}")
        print(f"single_side_thaw_batches={single}")
        print(f"mixed_side_thaw_batches={len(mixed)}")
        print(f"thaw_trigger_events={len(thaw_events)}")
        print(f"mixed_side_thaw_events={len(mixed_events)}")
        print(f"thaw_transact_times={len(thaw_times)}")
        print(f"mixed_side_thaw_transact_times={len(mixed_times)}")
        print(
            "all_thaw_batches_single_side="
            + ("yes" if not mixed else "no")
        )
        print(
            "all_thaw_trigger_events_single_side="
            + ("yes" if not mixed_events else "no")
        )
        print(
            "all_thaw_transact_times_single_side="
            + ("yes" if not mixed_times else "no")
        )
        for batch in mixed:
            print(
                "mixed_side_thaw="
                f"sequenceNo={batch['sequenceNo']} "
                f"event_type={batch['event_type']} "
                f"orders={batch['thawed_order_ids']}"
            )
        for group in mixed_events:
            print(
                "mixed_side_thaw_event="
                f"sequenceNo={group['sequenceNo']} "
                f"event_type={group['event_type']} "
                f"sides={'+'.join(sorted(group['sides']))} "
                f"orders={'|'.join(group['order_ids'])}"
            )
        for group in mixed_times:
            print(
                "mixed_side_thaw_transact_time="
                f"TransactTime={group['TransactTime']} "
                f"sides={'+'.join(sorted(group['sides']))} "
                f"orders={'|'.join(group['order_ids'])}"
            )

        if args.details:
            fieldnames = [
                "sequenceNo", "event_type", "clockAtArrival", "TransactTime",
                "thawed_count", "thawed_side", "thawed_order_ids", "thawed_prices",
                "thawed_sequenceNos", "frozen_after", "frozen_buys_after",
                "frozen_sells_after",
            ]
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                writer = csv.DictWriter(output, fieldnames=fieldnames, lineterminator="\n")
                writer.writeheader()
                writer.writerows(replay.thaw_batches)
            print(f"details={args.details}")
    except (OSError, ValueError, csv.Error) as error:
        print(f"analyze_frozen_orders: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
