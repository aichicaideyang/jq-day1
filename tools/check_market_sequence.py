#!/usr/bin/env python3
"""Check whether market Orders are immediately followed by Trade rows."""

import argparse
import csv
import sys
from collections import Counter, defaultdict


def read_csv(path, required):
    rows = []
    by_sequence = defaultdict(list)
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or not set(required).issubset(reader.fieldnames):
            missing = sorted(set(required) - set(reader.fieldnames or []))
            raise ValueError(f"{path}: missing columns {', '.join(missing)}")
        for line, row in enumerate(reader, 2):
            value = row.get("sequenceNo")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid sequenceNo {value!r}")
            sequence = int(value)
            rows.append((line, sequence, row))
            by_sequence[sequence].append((line, row))
    return rows, by_sequence


def references_order(order, trade):
    side = order.get("Side")
    order_id = order.get("ApplSeqNum")
    reference = trade.get("BidApplSeqNum") if side == "1" else trade.get("OfferApplSeqNum")
    return (
        side in {"1", "2"}
        and order_id is not None
        and reference == order_id
        and trade.get("SecurityID") == order.get("SecurityID")
        and trade.get("ChannelNo") == order.get("ChannelNo")
    )


def main():
    parser = argparse.ArgumentParser(
        description="Check whether every market Order has a Trade at sequenceNo + 1."
    )
    parser.add_argument("orders", metavar="ORDER.csv")
    parser.add_argument("trades", metavar="TRADE.csv")
    parser.add_argument(
        "--details",
        metavar="DETAILS.csv",
        help="write one diagnostic row for each market Order",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="return 1 when a market Order is missing an adjacent or associated Trade",
    )
    args = parser.parse_args()

    try:
        order_rows, _ = read_csv(
            args.orders,
            {
                "sequenceNo",
                "ApplSeqNum",
                "Side",
                "OrderType",
                "ChannelNo",
                "SecurityID",
            },
        )
        _, trades_by_sequence = read_csv(
            args.trades,
            {
                "sequenceNo",
                "ApplSeqNum",
                "ExecType",
                "BidApplSeqNum",
                "OfferApplSeqNum",
                "ChannelNo",
                "SecurityID",
            },
        )

        market_orders = [
            (line, sequence, row) for line, sequence, row in order_rows
            if row.get("OrderType") == "1"
        ]
        kind_counts = Counter()
        details = []
        missing = 0
        wrong_reference = 0
        multiple = 0

        for order_line, order_sequence, order in market_orders:
            expected_sequence = order_sequence + 1
            candidates = trades_by_sequence.get(expected_sequence, [])
            if not candidates:
                missing += 1
                kind = "missing"
                trade_line = ""
                trade = {}
                reference_match = False
            else:
                if len(candidates) > 1:
                    multiple += 1
                trade_line, trade = candidates[0]
                kind = trade.get("ExecType", "") or "unknown"
                kind_counts[kind] += 1
                reference_match = any(references_order(order, candidate) for _, candidate in candidates)
                if not reference_match:
                    wrong_reference += 1

            if args.details:
                details.append(
                    {
                        "order_line": order_line,
                        "order_sequenceNo": order_sequence,
                        "order_ApplSeqNum": order.get("ApplSeqNum", ""),
                        "Side": order.get("Side", ""),
                        "order_ChannelNo": order.get("ChannelNo", ""),
                        "order_SecurityID": order.get("SecurityID", ""),
                        "expected_trade_sequenceNo": expected_sequence,
                        "trade_found": bool(candidates),
                        "trade_line": trade_line,
                        "ExecType": trade.get("ExecType", ""),
                        "BidApplSeqNum": trade.get("BidApplSeqNum", ""),
                        "OfferApplSeqNum": trade.get("OfferApplSeqNum", ""),
                        "trade_ChannelNo": trade.get("ChannelNo", ""),
                        "trade_SecurityID": trade.get("SecurityID", ""),
                        "reference_match": reference_match,
                        "result": kind if candidates else "missing",
                    }
                )

        total = len(market_orders)
        adjacent = total - missing
        print(f"market_orders={total}")
        print(f"adjacent_trade_rows={adjacent}")
        print(f"adjacent_trade_F={kind_counts['F']}")
        print(f"adjacent_trade_cancel={kind_counts['4']}")
        print(f"missing_adjacent_trade={missing}")
        print(f"adjacent_trade_wrong_reference={wrong_reference}")
        print(f"multiple_trades_at_expected_sequence={multiple}")
        print(f"all_market_orders_have_adjacent_trade={'yes' if missing == 0 else 'no'}")
        print(
            "all_adjacent_trades_reference_market_order="
            f"{'yes' if adjacent and wrong_reference == 0 else 'no'}"
        )

        if args.details:
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                writer = csv.DictWriter(
                    output,
                    fieldnames=[
                        "order_line",
                        "order_sequenceNo",
                        "order_ApplSeqNum",
                        "Side",
                        "order_ChannelNo",
                        "order_SecurityID",
                        "expected_trade_sequenceNo",
                        "trade_found",
                        "trade_line",
                        "ExecType",
                        "BidApplSeqNum",
                        "OfferApplSeqNum",
                        "trade_ChannelNo",
                        "trade_SecurityID",
                        "reference_match",
                        "result",
                    ],
                    lineterminator="\n",
                )
                writer.writeheader()
                writer.writerows(details)
            print(f"details={args.details}")

        if args.strict and (missing or wrong_reference):
            return 1
    except (OSError, ValueError, csv.Error) as error:
        print(f"check_market_sequence: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
