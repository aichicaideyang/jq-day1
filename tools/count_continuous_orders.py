#!/usr/bin/env python3
"""Count continuous-auction Order rows and optionally compare Snapshot rows."""

import argparse
import csv
import sys


MORNING_START = 93_000_000
MORNING_END = 113_000_000
AFTERNOON_START = 130_000_000
AFTERNOON_END = 145_700_000


def read_order_counts(path):
    counts = {"morning": 0, "afternoon": 0, "continuous": 0, "total": 0}
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "TransactTime" not in reader.fieldnames:
            raise ValueError(f"{path}: missing TransactTime column")
        for line, row in enumerate(reader, 2):
            value = row.get("TransactTime")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid TransactTime {value!r}")
            transact_time = int(value)
            if MORNING_START <= transact_time < MORNING_END:
                counts["morning"] += 1
            elif AFTERNOON_START <= transact_time < AFTERNOON_END:
                counts["afternoon"] += 1
            if (
                MORNING_START <= transact_time < MORNING_END
                or AFTERNOON_START <= transact_time < AFTERNOON_END
            ):
                counts["continuous"] += 1
            counts["total"] += 1
    return counts


def count_snapshot_rows(path):
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.reader(source, strict=True)
        header = next(reader, None)
        if header is None:
            raise ValueError(f"{path}: missing header")
        return sum(1 for row in reader if row)


def main():
    parser = argparse.ArgumentParser(
        description="Count continuous-auction orders and compare their count with Snapshot rows."
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument(
        "--snapshot",
        metavar="SNAPSHOT.csv",
        help="also count Snapshot data rows and print the difference",
    )
    args = parser.parse_args()

    try:
        counts = read_order_counts(args.orders)
        print(f"morning_orders={counts['morning']}")
        print(f"afternoon_orders={counts['afternoon']}")
        print(f"total_orders={counts['total']}")
        print(f"continuous_orders={counts['continuous']}")
        print(f"outside_orders={counts['total'] - counts['continuous']}")
        if args.snapshot:
            snapshot_rows = count_snapshot_rows(args.snapshot)
            print(f"snapshot_rows={snapshot_rows}")
            print(
                "difference_orders_minus_snapshot="
                f"{counts['continuous'] - snapshot_rows}"
            )
    except (OSError, ValueError, csv.Error) as error:
        print(f"count_continuous_orders: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
