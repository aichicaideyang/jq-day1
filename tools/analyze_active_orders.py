#!/usr/bin/env python3
"""Measure active order-book entries in the order/trade CSV streams.

The script follows the same sequenceNo merge as EventReader and keeps one
OrderState per ApplSeqNum. Continuous limit/own-best orders are matched against
the current opposite queues, while reported market orders wait for their raw
Trade reports.  The count named ``book_active`` is the number of order IDs that
would be present in a BookSide index.  ``open_active`` also includes orders
waiting for a market-order report and is therefore useful as a diagnostic.

This is intentionally a sizing tool.  It does not implement the CYB price cage
or the deferred same-TransactTime recovery policy.  Run it with the same input
files used by reconstruct.  For a CYB file, the reported book peak is a safe
upper bound because frozen limit orders are counted until they are cancelled or
matched.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from collections import defaultdict, deque
from dataclasses import dataclass
from pathlib import Path
from typing import Deque, Dict, Iterator, Optional, TextIO, Tuple


CONTINUOUS_RANGES = ((93_000_000, 113_000_000), (130_000_000, 145_700_000))


def is_continuous(transact_time: int) -> bool:
    return any(start <= transact_time < end for start, end in CONTINUOUS_RANGES)


def integer(value: str, field: str) -> int:
    try:
        # Quantities in these CSVs may be written as 100 or 100.00.
        if "." in value:
            whole, fraction = value.split(".", 1)
            if fraction and set(fraction) != {"0"}:
                raise ValueError
            value = whole
        return int(value)
    except ValueError as error:
        raise ValueError(f"{field}: expected an integer, got {value!r}") from error


class CsvStream:
    def __init__(self, path: Path, kind: str):
        self.path = path
        self.kind = kind
        self.file: TextIO = path.open(newline="", encoding="utf-8")
        self.rows = csv.DictReader(self.file)
        self.line = 1
        required = {
            "order": {
                "sequenceNo", "TransactTime", "ApplSeqNum", "Side",
                "OrderType", "Price", "OrderQty",
            },
            "trade": {
                "sequenceNo", "TransactTime", "ApplSeqNum", "ExecType",
                "BidApplSeqNum", "OfferApplSeqNum", "TradePrice", "TradeQty",
            },
        }[kind]
        missing = sorted(required - set(self.rows.fieldnames or []))
        if missing:
            raise ValueError(f"{path}: missing columns {', '.join(missing)}")
        self.last_sequence: Optional[int] = None

    def next(self) -> Optional[dict[str, str]]:
        row = next(self.rows, None)
        if row is None:
            self.file.close()
            return None
        self.line += 1
        sequence = integer(row["sequenceNo"], "sequenceNo")
        if self.last_sequence is not None and sequence <= self.last_sequence:
            raise ValueError(
                f"{self.path}: line {self.line}: sequenceNo must be strictly increasing"
            )
        self.last_sequence = sequence
        return row


@dataclass
class OrderState:
    order_id: int
    side: str
    price: int
    remaining: int
    order_type: str
    in_book: bool = False


class ActiveOrderBook:
    def __init__(self) -> None:
        self.orders: Dict[int, OrderState] = {}
        self.levels: Dict[str, Dict[int, Deque[int]]] = {
            "1": defaultdict(deque),
            "2": defaultdict(deque),
        }
        self.pending_fills: Deque[Tuple[int, int, int, int]] = deque()
        self.total_book_sum = 0
        self.total_open_sum = 0
        self.observations = 0
        self.peak_book = (0, 0)
        self.peak_open = (0, 0)
        self.mismatches = 0

    def _clean_level(self, side: str, price: int) -> None:
        queue = self.levels[side].get(price)
        if queue is None:
            return
        while queue:
            state = self.orders.get(queue[0])
            if state is not None and state.in_book and state.remaining > 0:
                break
            queue.popleft()
        if not queue:
            self.levels[side].pop(price, None)

    def _best_price(self, side: str) -> Optional[int]:
        prices = []
        for price in list(self.levels[side]):
            self._clean_level(side, price)
            if price in self.levels[side]:
                prices.append(price)
        if not prices:
            return None
        return max(prices) if side == "1" else min(prices)

    def _add_to_book(self, state: OrderState) -> None:
        state.in_book = True
        self.levels[state.side][state.price].append(state.order_id)

    def _remove_from_book(self, state: OrderState) -> None:
        state.in_book = False

    def _reduce(self, order_id: int, quantity: int) -> None:
        state = self.orders.get(order_id)
        if state is None or state.remaining <= 0:
            return
        state.remaining = max(0, state.remaining - quantity)
        if state.remaining == 0 and state.in_book:
            self._remove_from_book(state)

    @staticmethod
    def _crosses(side: str, incoming_price: int, resting_price: int) -> bool:
        return resting_price <= incoming_price if side == "1" else resting_price >= incoming_price

    def _match_limit(self, incoming: OrderState) -> None:
        opposite = "2" if incoming.side == "1" else "1"
        while incoming.remaining > 0:
            best = self._best_price(opposite)
            if best is None or not self._crosses(incoming.side, incoming.price, best):
                break
            self._clean_level(opposite, best)
            resting_id = self.levels[opposite][best][0]
            resting = self.orders[resting_id]
            quantity = min(incoming.remaining, resting.remaining)
            buy_id = incoming.order_id if incoming.side == "1" else resting.order_id
            sell_id = resting.order_id if incoming.side == "1" else incoming.order_id
            self.pending_fills.append((buy_id, sell_id, best, quantity))
            incoming.remaining -= quantity
            self._reduce(resting.order_id, quantity)

    def add_order(self, row: dict[str, str]) -> None:
        order_id = integer(row["ApplSeqNum"], "ApplSeqNum")
        side = row["Side"]
        if side not in {"1", "2"}:
            raise ValueError(f"order {order_id}: unexpected Side {side!r}")
        order_type = row["OrderType"]
        state = OrderState(
            order_id,
            side,
            integer(row["Price"], "Price"),
            integer(row["OrderQty"], "OrderQty"),
            order_type,
        )
        if order_id in self.orders:
            raise ValueError(f"duplicate order ApplSeqNum {order_id}")
        self.orders[order_id] = state

        continuous = is_continuous(integer(row["TransactTime"], "TransactTime"))
        if not continuous:
            if order_type != "1":
                self._add_to_book(state)
            return

        if order_type == "1":
            # Reported market orders are not inserted into BookSide.
            return
        if order_type == "U":
            own_best = self._best_price(side)
            if own_best is None:
                state.remaining = 0
                return
            state.price = own_best
        self._match_limit(state)
        if state.remaining > 0:
            self._add_to_book(state)

    def process_trade(self, row: dict[str, str]) -> None:
        exec_type = row["ExecType"]
        bid = integer(row["BidApplSeqNum"], "BidApplSeqNum")
        offer = integer(row["OfferApplSeqNum"], "OfferApplSeqNum")
        quantity = integer(row["TradeQty"], "TradeQty")
        if exec_type == "4":
            order_id = bid or offer
            self._reduce(order_id, quantity)
            state = self.orders.get(order_id)
            if state is not None and not state.in_book:
                state.remaining = 0
            return
        if exec_type != "F":
            return

        price = integer(row["TradePrice"], "TradePrice")
        candidate = (bid, offer, price, quantity)
        if self.pending_fills and self.pending_fills[0] == candidate:
            self.pending_fills.popleft()
            return
        self.mismatches += 1
        self._reduce(bid, quantity)
        self._reduce(offer, quantity)

    def sample(self, sequence: int) -> None:
        book_active = sum(1 for state in self.orders.values() if state.in_book and state.remaining > 0)
        open_active = sum(1 for state in self.orders.values() if state.remaining > 0)
        self.total_book_sum += book_active
        self.total_open_sum += open_active
        self.observations += 1
        if book_active > self.peak_book[0]:
            self.peak_book = (book_active, sequence)
        if open_active > self.peak_open[0]:
            self.peak_open = (open_active, sequence)


def next_event(order_stream: CsvStream, trade_stream: CsvStream,
               order_row: Optional[dict[str, str]],
               trade_row: Optional[dict[str, str]]) -> Tuple[Optional[dict[str, str]], Optional[dict[str, str]], Optional[str]]:
    if order_row is None and trade_row is None:
        return None, None, None
    if trade_row is None or (order_row is not None and
                            int(order_row["sequenceNo"]) < int(trade_row["sequenceNo"])):
        return order_row, order_stream.next(), "order"
    if order_row is not None and int(order_row["sequenceNo"]) == int(trade_row["sequenceNo"]):
        raise ValueError(f"duplicate sequenceNo {order_row['sequenceNo']}")
    return trade_row, trade_stream.next(), "trade"


def analyze(orders_path: Path, trades_path: Path) -> dict[str, object]:
    orders = CsvStream(orders_path, "order")
    trades = CsvStream(trades_path, "trade")
    order_row = orders.next()
    trade_row = trades.next()
    book = ActiveOrderBook()
    last_sequence = 0
    events = 0
    order_count = 0
    trade_count = 0
    cancel_count = 0
    while order_row is not None or trade_row is not None:
        event, next_row, kind = next_event(orders, trades, order_row, trade_row)
        if event is None or kind is None:
            break
        sequence = integer(event["sequenceNo"], "sequenceNo")
        if sequence <= last_sequence:
            raise ValueError(f"duplicate or descending sequenceNo {sequence}")
        last_sequence = sequence
        if kind == "order":
            book.add_order(event)
            order_count += 1
            order_row = next_row
        else:
            book.process_trade(event)
            trade_count += 1
            if event["ExecType"] == "4":
                cancel_count += 1
            trade_row = next_row
        book.sample(sequence)
        events += 1

    avg_book = book.total_book_sum / book.observations if book.observations else 0.0
    avg_open = book.total_open_sum / book.observations if book.observations else 0.0
    reserve = 1 << max(0, math.ceil(math.log2(max(1, book.peak_book[0] * 1.25))))
    return {
        "orders": order_count,
        "trades": trade_count - cancel_count,
        "cancels": cancel_count,
        "events": events,
        "book_peak": book.peak_book[0],
        "book_peak_sequence": book.peak_book[1],
        "book_average": avg_book,
        "open_peak": book.peak_open[0],
        "open_peak_sequence": book.peak_open[1],
        "open_average": avg_open,
        "recommended_reserve": reserve,
        "unconfirmed_predicted_fills": len(book.pending_fills),
        "trade_mismatches": book.mismatches,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dataset", nargs=3, action="append", required=True,
        metavar=("SYMBOL", "ORDER_CSV", "TRADE_CSV"),
        help="dataset to analyze, repeat once per symbol",
    )
    parser.add_argument(
        "--write-config", type=Path,
        help="write per-symbol peaks and the recommended reserve as JSON",
    )
    args = parser.parse_args()
    results: dict[str, dict[str, object]] = {}
    try:
        for symbol, orders, trades in args.dataset:
            if symbol in results:
                raise ValueError(f"duplicate symbol {symbol}")
            results[symbol] = analyze(Path(orders), Path(trades))
    except (OSError, ValueError) as error:
        print(f"analyze_active_orders: {error}", file=sys.stderr)
        return 1
    print("symbol,orders,trades,cancels,book_peak,book_average,open_peak,open_average,recommended_reserve")
    for symbol, result in results.items():
        print(
            f"{symbol},{result['orders']},{result['trades']},{result['cancels']},"
            f"{result['book_peak']},{result['book_average']:.2f},"
            f"{result['open_peak']},{result['open_average']:.2f},"
            f"{result['recommended_reserve']}"
        )
        print(
            f"  {symbol}: peak_sequenceNo={result['book_peak_sequence']} "
            f"unconfirmed_predicted_fills={result['unconfirmed_predicted_fills']} "
            f"trade_mismatches={result['trade_mismatches']}"
        )
    peaks = [int(result["book_peak"]) for result in results.values()]
    average_peak = sum(peaks) / len(peaks)
    max_peak = max(peaks)
    recommended = 1 << max(0, math.ceil(math.log2(max(1, max_peak * 1.25))))
    print(f"all_symbols_average_peak={average_peak:.2f}")
    print(f"all_symbols_max_peak={max_peak}")
    print(f"all_symbols_recommended_initial_reserve={recommended}")
    if args.write_config:
        config = {
            "datasets": results,
            "average_book_peak": average_peak,
            "max_book_peak": max_peak,
            "recommended_initial_reserve": recommended,
        }
        args.write_config.parent.mkdir(parents=True, exist_ok=True)
        args.write_config.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
        print(f"wrote_config={args.write_config}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
