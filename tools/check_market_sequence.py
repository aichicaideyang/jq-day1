#!/usr/bin/env python3
"""Check the record immediately following each market Order in the merged feed."""

import argparse
import csv
import sys
from collections import Counter


def read_csv(path, source_name, required, security_columns=()):
    rows = []
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        fieldnames = set(reader.fieldnames or [])
        missing = sorted(set(required) - fieldnames)
        if security_columns and not fieldnames.intersection(security_columns):
            missing.append(" or ".join(security_columns))
        if reader.fieldnames is None or missing:
            raise ValueError(f"{path}: missing columns {', '.join(missing)}")
        for line, row in enumerate(reader, 2):
            value = row.get("sequenceNo")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid sequenceNo {value!r}")
            rows.append((int(value), source_name, line, row))
    return rows


def references_order(order, trade):
    side = order.get("Side")
    order_id = order.get("ApplSeqNum")
    reference = trade.get("BidApplSeqNum") if side == "1" else trade.get("OfferApplSeqNum")
    return (
        side in {"1", "2"}
        and order_id is not None
        and reference == order_id
        and trade.get("secid", trade.get("SecurityID")) == order.get("SecurityID")
    )


def main():
    parser = argparse.ArgumentParser(
        description=(
            "Check whether the first merged-feed record after every market Order "
            "is its Trade row."
        )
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
        help="return 1 when the next merged record is not an associated Trade",
    )
    args = parser.parse_args()

    try:
        order_events = read_csv(
            args.orders,
            "order",
            {
                "sequenceNo",
                "ApplSeqNum",
                "Side",
                "OrderType",
                "ChannelNo",
            },
            security_columns=("secid", "SecurityID"),
        )
        trade_events = read_csv(
            args.trades,
            "trade",
            {
                "sequenceNo",
                "ApplSeqNum",
                "ExecType",
                "BidApplSeqNum",
                "OfferApplSeqNum",
                "ChannelNo",
            },
            security_columns=("secid", "SecurityID"),
        )
        events = sorted(order_events + trade_events, key=lambda event: event[0])
        duplicate_sequences = [
            events[index][0]
            for index in range(1, len(events))
            if events[index - 1][0] == events[index][0]
        ]
        if duplicate_sequences:
            raise ValueError(
                "duplicate sequenceNo in merged input: "
                + ", ".join(str(value) for value in sorted(set(duplicate_sequences)))
            )

        market_positions = [
            index
            for index, (_, source, _, row) in enumerate(events)
            if source == "order" and row.get("OrderType") == "1"
        ]
        kind_counts = Counter()
        details = []
        next_order = 0
        wrong_reference = 0
        end_of_input = 0

        for position in market_positions:
            order_sequence, _, order_line, order = events[position]
            if position + 1 == len(events):
                next_sequence = ""
                next_source = "eof"
                next_line = ""
                next_trade = {}
                reference_match = False
                result = "eof"
                end_of_input += 1
            else:
                next_sequence, next_source, next_line, next_row = events[position + 1]
                next_trade = next_row if next_source == "trade" else {}
                if next_source == "trade":
                    kind = next_row.get("ExecType", "") or "unknown"
                    kind_counts[kind] += 1
                    reference_match = references_order(order, next_row)
                    if not reference_match:
                        wrong_reference += 1
                    result = kind if reference_match else "wrong_reference"
                else:
                    reference_match = False
                    result = "next_order"
                    next_order += 1

            if args.details:
                details.append(
                    {
                        "order_line": order_line,
                        "order_sequenceNo": order_sequence,
                        "order_ApplSeqNum": order.get("ApplSeqNum", ""),
                        "Side": order.get("Side", ""),
                        "order_ChannelNo": order.get("ChannelNo", ""),
                        "order_SecurityID": order.get("SecurityID", ""),
                        "next_sequenceNo": next_sequence,
                        "next_source": next_source,
                        "next_trade_line": next_line if next_source == "trade" else "",
                        "ExecType": next_trade.get("ExecType", ""),
                        "BidApplSeqNum": next_trade.get("BidApplSeqNum", ""),
                        "OfferApplSeqNum": next_trade.get("OfferApplSeqNum", ""),
                        "trade_ChannelNo": next_trade.get("ChannelNo", ""),
                        "trade_SecurityID": next_trade.get(
                            "secid", next_trade.get("SecurityID", "")
                        ),
                        "reference_match": reference_match,
                        "result": result,
                    }
                )

        total = len(market_positions)
        next_trade_rows = total - next_order - end_of_input
        print(f"market_orders={total}")
        print(f"next_trade_rows={next_trade_rows}")
        print(f"next_trade_F={kind_counts['F']}")
        print(f"next_trade_cancel={kind_counts['4']}")
        print(f"next_event_is_order={next_order}")
        print(f"end_of_input_after_market_order={end_of_input}")
        print(f"next_trade_wrong_reference={wrong_reference}")
        print(f"all_market_orders_have_next_trade={'yes' if next_trade_rows == total else 'no'}")
        print(
            "all_next_trades_reference_market_order="
            f"{'yes' if next_trade_rows and wrong_reference == 0 else 'no'}"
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
                        "next_sequenceNo",
                        "next_source",
                        "next_trade_line",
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

        if args.strict and (next_trade_rows != total or wrong_reference):
            return 1
    except (OSError, ValueError, csv.Error) as error:
        print(f"check_market_sequence: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
