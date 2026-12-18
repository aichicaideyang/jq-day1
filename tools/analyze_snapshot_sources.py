#!/usr/bin/env python3
"""Match Snapshot caa values to Order and Trade clockAtArrival values."""

import argparse
import csv
import sys
from collections import Counter, defaultdict


def read_event_times(path, kind):
    by_time = defaultdict(list)
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "clockAtArrival" not in reader.fieldnames:
            raise ValueError(f"{path}: missing clockAtArrival column")
        for line, row in enumerate(reader, 2):
            value = row.get("clockAtArrival")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid clockAtArrival {value!r}")
            by_time[int(value)].append(
                {
                    "kind": kind,
                    "line": line,
                    "sequenceNo": row.get("sequenceNo", ""),
                    "ApplSeqNum": row.get("ApplSeqNum", ""),
                    "TransactTime": row.get("TransactTime", ""),
                }
            )
    return by_time


def snapshot_rows(path):
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "caa" not in reader.fieldnames:
            raise ValueError(f"{path}: missing caa column")
        for line, row in enumerate(reader, 2):
            value = row.get("caa")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid caa {value!r}")
            yield line, int(value), row


def write_details(path, rows):
    fields = [
        "snapshot_line",
        "caa",
        "source",
        "order_count",
        "trade_count",
        "order_refs",
        "trade_refs",
    ]
    with open(path, "w", encoding="utf-8", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=fields, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(
        description="Classify each Snapshot caa by matching Order and Trade arrival times."
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument("snapshot", metavar="SNAPSHOT.csv")
    parser.add_argument(
        "--details",
        metavar="DETAILS.csv",
        help="write one source-classification row for each Snapshot row",
    )
    args = parser.parse_args()

    try:
        orders = read_event_times(args.orders, "Order")
        trades = read_event_times(args.trades, "Trade")
        counts = Counter()
        details = []
        previous_caa = None

        for line, caa, _ in snapshot_rows(args.snapshot):
            if previous_caa is not None and caa <= previous_caa:
                counts["snapshot_non_increasing_caa"] += 1
            previous_caa = caa
            order_matches = orders.get(caa, [])
            trade_matches = trades.get(caa, [])
            if order_matches and trade_matches:
                source = "both"
            elif order_matches:
                source = "Order"
            elif trade_matches:
                source = "Trade"
            else:
                source = "none"
            counts[source] += 1
            if len(order_matches) > 1:
                counts["duplicate_order_caa"] += 1
            if len(trade_matches) > 1:
                counts["duplicate_trade_caa"] += 1
            if args.details:
                details.append(
                    {
                        "snapshot_line": line,
                        "caa": caa,
                        "source": source,
                        "order_count": len(order_matches),
                        "trade_count": len(trade_matches),
                        "order_refs": "|".join(
                            f"{item['sequenceNo']}/{item['ApplSeqNum']}"
                            for item in order_matches
                        ),
                        "trade_refs": "|".join(
                            f"{item['sequenceNo']}/{item['ApplSeqNum']}/{item['TransactTime']}"
                            for item in trade_matches
                        ),
                    }
                )

        total = sum(counts[key] for key in ("Order", "Trade", "both", "none"))
        print(f"snapshot_rows={total}")
        print(f"snapshot_from_order={counts['Order']}")
        print(f"snapshot_from_trade={counts['Trade']}")
        print(f"snapshot_matching_both={counts['both']}")
        print(f"snapshot_without_exact_source={counts['none']}")
        print(f"duplicate_order_caa_rows={counts['duplicate_order_caa']}")
        print(f"duplicate_trade_caa_rows={counts['duplicate_trade_caa']}")
        print(f"snapshot_non_increasing_caa_rows={counts['snapshot_non_increasing_caa']}")
        if args.details:
            write_details(args.details, details)
            print(f"details={args.details}")
    except (OSError, ValueError, csv.Error) as error:
        print(f"analyze_snapshot_sources: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
