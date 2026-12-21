#!/usr/bin/env python3
"""Check whether continuous-auction cancel Trades have corresponding Snapshot rows."""

import argparse
import bisect
import csv
import sys
from collections import defaultdict


MORNING_START = 93_000_000
MORNING_END = 113_000_000
AFTERNOON_START = 130_000_000
AFTERNOON_END = 145_700_000


def is_continuous(transact_time):
    return (
        MORNING_START <= transact_time < MORNING_END
        or AFTERNOON_START <= transact_time < AFTERNOON_END
    )


def parse_nonnegative(value, field, path, line):
    if value is None or not value.isascii() or not value.isdigit():
        raise ValueError(f"{path}:{line}: invalid {field} {value!r}")
    return int(value)


def read_cancels(path):
    cancels = []
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        required = {
            "sequenceNo",
            "ApplSeqNum",
            "clockAtArrival",
            "TransactTime",
            "ExecType",
            "BidApplSeqNum",
            "OfferApplSeqNum",
        }
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            missing = ", ".join(sorted(required - set(reader.fieldnames or [])))
            raise ValueError(f"{path}: missing {missing}")
        for line, row in enumerate(reader, 2):
            if row["ExecType"] != "4":
                continue
            transact_time = parse_nonnegative(
                row.get("TransactTime"), "TransactTime", path, line
            )
            if not is_continuous(transact_time):
                continue
            cancels.append(
                {
                    "line": line,
                    "sequenceNo": parse_nonnegative(
                        row.get("sequenceNo"), "sequenceNo", path, line
                    ),
                    "ApplSeqNum": parse_nonnegative(
                        row.get("ApplSeqNum"), "ApplSeqNum", path, line
                    ),
                    "clockAtArrival": parse_nonnegative(
                        row.get("clockAtArrival"), "clockAtArrival", path, line
                    ),
                    "TransactTime": transact_time,
                    "BidApplSeqNum": row.get("BidApplSeqNum", ""),
                    "OfferApplSeqNum": row.get("OfferApplSeqNum", ""),
                }
            )
    return cancels


def read_snapshots(path):
    rows = []
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        required = {"caa", "sno", "asn", "tst"}
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            missing = ", ".join(sorted(required - set(reader.fieldnames or [])))
            raise ValueError(f"{path}: missing {missing}")
        for line, row in enumerate(reader, 2):
            rows.append(
                {
                    "line": line,
                    "caa": parse_nonnegative(row.get("caa"), "caa", path, line),
                    "sno": parse_nonnegative(row.get("sno"), "sno", path, line),
                    "asn": parse_nonnegative(row.get("asn"), "asn", path, line),
                    "tst": parse_nonnegative(row.get("tst"), "tst", path, line),
                }
            )
    return rows


def lines_for(mapping, value):
    return mapping.get(value, [])


def format_lines(rows):
    return "|".join(str(row["line"]) for row in rows)


def format_snapshot_refs(rows):
    return "|".join(
        f"line={row['line']},sno={row['sno']},asn={row['asn']},caa={row['caa']}"
        for row in rows
    )


def main():
    parser = argparse.ArgumentParser(
        description=(
            "Check continuous-auction cancel Trades against Snapshot asn, sno and caa "
            "matches."
        )
    )
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument("snapshot", metavar="SNAPSHOT.csv")
    parser.add_argument(
        "--details",
        metavar="DETAILS.csv",
        help="write one diagnostic row for every continuous-auction cancel",
    )
    parser.add_argument(
        "--strict-asn",
        action="store_true",
        help="return 1 when a continuous cancel has no Snapshot with the same asn",
    )
    args = parser.parse_args()

    try:
        cancels = read_cancels(args.trades)
        snapshots = read_snapshots(args.snapshot)
        by_asn = defaultdict(list)
        by_sno = defaultdict(list)
        by_caa = defaultdict(list)
        for row in snapshots:
            by_asn[row["asn"]].append(row)
            by_sno[row["sno"]].append(row)
            by_caa[row["caa"]].append(row)

        ordered_snapshots = sorted(snapshots, key=lambda row: (row["sno"], row["line"]))
        ordered_snos = [row["sno"] for row in ordered_snapshots]
        details = []
        asn_missing = 0
        sno_missing = 0
        caa_missing = 0
        any_exact_missing = 0

        for cancel in cancels:
            asn_matches = lines_for(by_asn, cancel["ApplSeqNum"])
            sno_matches = lines_for(by_sno, cancel["sequenceNo"])
            caa_matches = lines_for(by_caa, cancel["clockAtArrival"])
            if not asn_matches:
                asn_missing += 1
            if not sno_matches:
                sno_missing += 1
            if not caa_matches:
                caa_missing += 1
            if not (asn_matches or sno_matches or caa_matches):
                any_exact_missing += 1

            position = bisect.bisect_left(ordered_snos, cancel["sequenceNo"])
            before = ordered_snapshots[position - 1] if position else None
            after = ordered_snapshots[position] if position < len(ordered_snapshots) else None
            if args.details:
                details.append(
                    {
                        "trade_line": cancel["line"],
                        "trade_sequenceNo": cancel["sequenceNo"],
                        "trade_ApplSeqNum": cancel["ApplSeqNum"],
                        "clockAtArrival": cancel["clockAtArrival"],
                        "TransactTime": cancel["TransactTime"],
                        "BidApplSeqNum": cancel["BidApplSeqNum"],
                        "OfferApplSeqNum": cancel["OfferApplSeqNum"],
                        "asn_snapshot_lines": format_lines(asn_matches),
                        "sno_snapshot_lines": format_lines(sno_matches),
                        "caa_snapshot_lines": format_lines(caa_matches),
                        "exact_match": bool(asn_matches or sno_matches or caa_matches),
                        "snapshot_before_by_sno": format_snapshot_refs([before]) if before else "",
                        "snapshot_after_by_sno": format_snapshot_refs([after]) if after else "",
                    }
                )

        total = len(cancels)
        print(f"continuous_cancel_trades={total}")
        print(f"cancel_asn_matched={total - asn_missing}")
        print(f"cancel_asn_missing={asn_missing}")
        print(f"cancel_sno_matched={total - sno_missing}")
        print(f"cancel_sno_missing={sno_missing}")
        print(f"cancel_caa_matched={total - caa_missing}")
        print(f"cancel_caa_missing={caa_missing}")
        print(f"cancel_without_any_exact_match={any_exact_missing}")
        for cancel in cancels:
            if not by_asn.get(cancel["ApplSeqNum"]):
                print(
                    "cancel_asn_missing_row="
                    f"trade_line={cancel['line']} "
                    f"sequenceNo={cancel['sequenceNo']} "
                    f"ApplSeqNum={cancel['ApplSeqNum']} "
                    f"clockAtArrival={cancel['clockAtArrival']}"
                )

        if args.details:
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                fieldnames = [
                    "trade_line",
                    "trade_sequenceNo",
                    "trade_ApplSeqNum",
                    "clockAtArrival",
                    "TransactTime",
                    "BidApplSeqNum",
                    "OfferApplSeqNum",
                    "asn_snapshot_lines",
                    "sno_snapshot_lines",
                    "caa_snapshot_lines",
                    "exact_match",
                    "snapshot_before_by_sno",
                    "snapshot_after_by_sno",
                ]
                writer = csv.DictWriter(output, fieldnames=fieldnames, lineterminator="\n")
                writer.writeheader()
                writer.writerows(details)
            print(f"details={args.details}")

        if args.strict_asn and asn_missing:
            return 1
    except (OSError, ValueError, csv.Error) as error:
        print(f"check_continuous_cancel_snapshots: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
