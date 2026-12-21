#!/usr/bin/env python3
"""Classify Snapshot rows by the source event matching their asn."""

import argparse
import csv
import sys
from collections import Counter, defaultdict


def parse_nonnegative(value, field, path, line):
    if value is None or not value.isascii() or not value.isdigit():
        raise ValueError(f"{path}:{line}: invalid {field} {value!r}")
    return int(value)


def read_events(path, kind):
    events = defaultdict(list)
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        required = {"ApplSeqNum", "sequenceNo", "clockAtArrival", "TransactTime"}
        if kind == "Trade":
            required.add("ExecType")
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            missing = ", ".join(sorted(required - set(reader.fieldnames or [])))
            raise ValueError(f"{path}: missing {missing}")
        for line, row in enumerate(reader, 2):
            asn = parse_nonnegative(row.get("ApplSeqNum"), "ApplSeqNum", path, line)
            sequence = parse_nonnegative(row.get("sequenceNo"), "sequenceNo", path, line)
            caa = parse_nonnegative(row.get("clockAtArrival"), "clockAtArrival", path, line)
            transact_time = parse_nonnegative(
                row.get("TransactTime"), "TransactTime", path, line
            )
            if kind == "Order":
                source = "Order"
            else:
                execution_type = row["ExecType"]
                source = {
                    "F": "TradeF",
                    "4": "TradeCancel",
                }.get(execution_type, f"Trade({execution_type})")
            events[asn].append(
                {
                    "source": source,
                    "line": line,
                    "sequenceNo": sequence,
                    "caa": caa,
                    "TransactTime": transact_time,
                    "ApplSeqNum": asn,
                }
            )
    return events


def read_snapshots(path):
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        required = {"caa", "sno", "asn", "tst"}
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            missing = ", ".join(sorted(required - set(reader.fieldnames or [])))
            raise ValueError(f"{path}: missing {missing}")
        for line, row in enumerate(reader, 2):
            yield (
                line,
                parse_nonnegative(row.get("caa"), "caa", path, line),
                parse_nonnegative(row.get("sno"), "sno", path, line),
                parse_nonnegative(row.get("asn"), "asn", path, line),
                parse_nonnegative(row.get("tst"), "tst", path, line),
            )


def format_matches(matches):
    return "|".join(
        f"{item['source']}(line={item['line']},seq={item['sequenceNo']},"
        f"caa={item['caa']},tst={item['TransactTime']})"
        for item in matches
    )


def classify(matches):
    sources = sorted({item["source"] for item in matches})
    if not sources:
        return "unknown"
    if len(sources) == 1:
        return sources[0]
    return "+".join(sources)


def main():
    parser = argparse.ArgumentParser(
        description="Classify Snapshot asn values by matching Order and Trade ApplSeqNum."
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument("snapshot", metavar="SNAPSHOT.csv")
    parser.add_argument(
        "--details",
        metavar="DETAILS.csv",
        help="write the matching source events for every Snapshot row",
    )
    args = parser.parse_args()

    try:
        orders = read_events(args.orders, "Order")
        trades = read_events(args.trades, "Trade")
        counts = Counter()
        details = []
        for line, caa, sno, asn, tst in read_snapshots(args.snapshot):
            order_matches = orders.get(asn, [])
            trade_matches = trades.get(asn, [])
            matches = order_matches + trade_matches
            source = classify(matches)
            counts[source] += 1
            if len(order_matches) > 1:
                counts["duplicate_order_asn_rows"] += 1
            if len(trade_matches) > 1:
                counts["duplicate_trade_asn_rows"] += 1
            if args.details:
                details.append(
                    {
                        "snapshot_line": line,
                        "caa": caa,
                        "sno": sno,
                        "asn": asn,
                        "tst": tst,
                        "source": source,
                        "order_matches": format_matches(order_matches),
                        "trade_matches": format_matches(trade_matches),
                    }
                )

        snapshot_rows = sum(
            count
            for source, count in counts.items()
            if source not in {"duplicate_order_asn_rows", "duplicate_trade_asn_rows"}
        )
        print(f"snapshot_rows={snapshot_rows}")
        for source, count in sorted(counts.items()):
            if not source.startswith("duplicate_"):
                print(f"snapshot_asn_{source}={count}")
        print(f"duplicate_order_asn_rows={counts['duplicate_order_asn_rows']}")
        print(f"duplicate_trade_asn_rows={counts['duplicate_trade_asn_rows']}")
        if args.details:
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                writer = csv.DictWriter(
                    output,
                    fieldnames=[
                        "snapshot_line",
                        "caa",
                        "sno",
                        "asn",
                        "tst",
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
        print(f"analyze_snapshot_asn: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
