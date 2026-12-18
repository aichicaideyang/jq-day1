#!/usr/bin/env python3
"""Classify Snapshot CAA rows by Order and Trade execution type."""

import argparse
import csv
import sys
from collections import Counter, defaultdict


def read_orders(path):
    events = defaultdict(list)
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "clockAtArrival" not in reader.fieldnames:
            raise ValueError(f"{path}: missing clockAtArrival column")
        for line, row in enumerate(reader, 2):
            value = row.get("clockAtArrival")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid clockAtArrival {value!r}")
            events[int(value)].append(
                f"Order(line={line},seq={row.get('sequenceNo', '')},asn={row.get('ApplSeqNum', '')})"
            )
    return events


def read_trades(path):
    events = defaultdict(list)
    kinds = Counter()
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        required = {"clockAtArrival", "ExecType"}
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            raise ValueError(f"{path}: missing clockAtArrival or ExecType column")
        for line, row in enumerate(reader, 2):
            value = row.get("clockAtArrival")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid clockAtArrival {value!r}")
            execution_type = row["ExecType"]
            kind = {"F": "TradeF", "4": "TradeCancel"}.get(
                execution_type, f"Trade({execution_type})"
            )
            kinds[kind] += 1
            events[int(value)].append(
                f"{kind}(line={line},seq={row.get('sequenceNo', '')},asn={row.get('ApplSeqNum', '')})"
            )
    return events, kinds


def read_snapshot(path):
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "caa" not in reader.fieldnames:
            raise ValueError(f"{path}: missing caa column")
        for line, row in enumerate(reader, 2):
            value = row.get("caa")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid caa {value!r}")
            yield line, int(value)


def main():
    parser = argparse.ArgumentParser(
        description="Classify each Snapshot row by exact CAA matches in Order and Trade CSVs."
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument("snapshot", metavar="SNAPSHOT.csv")
    parser.add_argument("--details", metavar="DETAILS.csv")
    args = parser.parse_args()

    try:
        orders = read_orders(args.orders)
        trades, trade_kinds = read_trades(args.trades)
        counts = Counter()
        details = []
        for line, caa in read_snapshot(args.snapshot):
            order_matches = orders.get(caa, [])
            trade_matches = trades.get(caa, [])
            source_parts = ["Order"] if order_matches else []
            source_parts.extend(
                sorted({entry.split("(", 1)[0] for entry in trade_matches})
            )
            source = "+".join(source_parts) or "none"
            counts[source] += 1
            if args.details:
                details.append(
                    {
                        "snapshot_line": line,
                        "caa": caa,
                        "source": source,
                        "order_matches": "|".join(order_matches),
                        "trade_matches": "|".join(trade_matches),
                    }
                )

        print(f"snapshot_rows={sum(counts.values())}")
        for source, count in sorted(counts.items()):
            print(f"snapshot_source_{source}={count}")
        print(f"input_order_caa_values={len(orders)}")
        print(f"input_trade_caa_values={len(trades)}")
        print(f"input_trade_F_rows={trade_kinds['TradeF']}")
        print(f"input_trade_cancel_rows={trade_kinds['TradeCancel']}")
        if args.details:
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                writer = csv.DictWriter(
                    output,
                    fieldnames=[
                        "snapshot_line",
                        "caa",
                        "source",
                        "order_matches",
                        "trade_matches",
                    ],
                    lineterminator="\n",
                )
                writer.writeheader()
                writer.writerows(details)
            print(f"details={args.details}")
    except (OSError, ValueError, csv.Error) as error:
        print(f"analyze_snapshot_triggers: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
