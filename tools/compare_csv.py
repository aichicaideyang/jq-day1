"""Compare shared CSV columns in their original record order."""

import argparse
import csv
import re
import sys
from decimal import Decimal
from itertools import zip_longest


NUMERIC_FIELDS = {
    "sequenceNo", "clockAtArrival", "channelNo", "ApplSeqNum",
    "BidApplSeqNum", "OfferApplSeqNum", "OrderQty", "TradeQty",
    "nts", "cvl", "cto",
}
NUMBER = re.compile(r"-?[0-9]+(?:\.[0-9]+)?")


def number(value, original_price=False):
    if NUMBER.fullmatch(value) is None:
        raise ValueError(f"expected a decimal number, got {value!r}")
    if original_price and "." not in value:
        # Insert the decimal point in the N13(4) integer without rounding.
        sign = "-" if value.startswith("-") else ""
        digits = value[len(sign):].zfill(5)
        value = f"{sign}{digits[:-4]}.{digits[-4:]}"
    return Decimal(value)


def equivalent(field, original, exported, price_field):
    if field == price_field:
        return number(original, original_price=True) == number(exported)
    if original == exported:
        return True
    if field in NUMERIC_FIELDS:
        return number(original) == number(exported)
    if field in {"OrdType", "OrderType"}:
        return original.upper() == exported.upper()
    return original == exported


def columns(reader, path, price_field):
    header = next(reader, [])
    if not header or "" in header:
        raise ValueError(f"{path}: missing or empty header field")
    indices = {name: index for index, name in enumerate(header)}
    if len(indices) != len(header):
        raise ValueError(f"{path}: duplicate header field")
    if price_field == "Price" and "OrdType" not in indices:
        return {"OrdType" if name == "OrderType" else name: index for name, index in indices.items()}
    return indices


def records(reader, path, width):
    while True:
        line = reader.line_num + 1
        try:
            row = next(reader)
        except StopIteration:
            return
        except csv.Error as error:
            raise ValueError(f"{path}:{line}: {error}") from error
        if len(row) != width:
            raise ValueError(f"{path}:{line}: expected {width} fields, got {len(row)}")
        yield line, row


def compare(original_reader, exported_reader, original_path, exported_path, price_field):
    original_columns = columns(original_reader, original_path, price_field)
    exported_columns = columns(exported_reader, exported_path, price_field)
    shared = [
        (name, index, exported_columns[name])
        for name, index in original_columns.items()
        if name in exported_columns
    ]
    if not shared:
        raise ValueError("the two files have no shared columns to compare")

    original_rows = records(original_reader, original_path, len(original_columns))
    exported_rows = records(exported_reader, exported_path, len(exported_columns))
    count = 0
    for original, exported in zip_longest(original_rows, exported_rows):
        if original is None:
            print(f"Row count mismatch: {exported_path}:{exported[0]} is an extra exported record.",
                  file=sys.stderr)
            return 1
        if exported is None:
            print(f"Row count mismatch: {original_path}:{original[0]} has no exported record.",
                  file=sys.stderr)
            return 1

        original_line, original_row = original
        exported_line, exported_row = exported
        for name, original_index, exported_index in shared:
            before = original_row[original_index]
            after = exported_row[exported_index]
            try:
                matches = equivalent(name, before, after, price_field)
            except ValueError as error:
                raise ValueError(f"field {name}, {original_path}:{original_line}, "
                                 f"{exported_path}:{exported_line}, original={before!r}, "
                                 f"exported={after!r}: {error}") from error
            if not matches:
                print(f"Mismatch: field {name}, {original_path}:{original_line}, {exported_path}:{exported_line}, "
                      f"original={before!r}, exported={after!r}", file=sys.stderr)
                return 1
        count += 1

    names = ", ".join(name for name, _, _ in shared)
    print(f"Match: {count} records, {len(shared)} shared columns ({names}).")
    return 0


def main(kind, price_field):
    parser = argparse.ArgumentParser(description=f"Compare original and exported {kind} CSV files.")
    parser.add_argument("original", metavar="ORIGINAL.csv")
    parser.add_argument("exported", metavar="EXPORTED.csv")
    args = parser.parse_args()
    try:
        with open(args.original, encoding="utf-8-sig", newline="") as original, \
             open(args.exported, encoding="utf-8-sig", newline="") as exported:
            return compare(csv.reader(original, strict=True), csv.reader(exported, strict=True),
                           args.original, args.exported, price_field)
    except (OSError, ValueError, csv.Error) as error:
        print(f"Input error: {error}", file=sys.stderr)
        return 2
