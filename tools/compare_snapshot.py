#!/usr/bin/env python3
"""Compare snapshot CSV fields by caa. Use cmp separately for byte equality."""

import argparse
import csv
import sys
from typing import NamedTuple


FIELDS = ["caa", "secid", "sno", "asn", "tst", "nts", "cvl", "cto", "lpr", "opx"]
FIELDS += [f"bp{level}" for level in range(5, 0, -1)]
FIELDS += [f"ap{level}" for level in range(1, 6)]
FIELDS += [f"bs{level}" for level in range(5, 0, -1)]
FIELDS += [f"as{level}" for level in range(1, 6)]


class Row(NamedTuple):
    caa: int
    line: int
    fields: list[str]


class UnorderedCAA(ValueError):
    pass


def rows(source):
    reader = csv.reader(source, strict=True)
    try:
        header = next(reader, [])
        if header != FIELDS:
            raise ValueError(f"{source.name}:1: unexpected snapshot header\n"
                             f"Expected: {','.join(FIELDS)}\nActual:   {','.join(header)}")
        for fields in reader:
            if len(fields) != len(FIELDS):
                raise ValueError(f"{source.name}:{reader.line_num}: expected {len(FIELDS)} fields, "
                                 f"got {len(fields)}")
            if not fields[0].isascii() or not fields[0].isdigit():
                raise ValueError(f"{source.name}:{reader.line_num}: invalid caa {fields[0]!r}")
            yield Row(int(fields[0]), reader.line_num, fields)
    except csv.Error as error:
        raise ValueError(f"{source.name}:{reader.line_num}: {error}") from error


def rows_by_caa(source, *, reorder=False):
    records = rows(source)
    if reorder:
        records = sorted(records, key=lambda row: row.caa)
    previous = -1
    for row in records:
        if row.caa < previous:
            raise UnorderedCAA
        if row.caa == previous:
            raise ValueError(f"{source.name}:{row.line}: duplicate caa {row.caa}")
        previous = row.caa
        yield row


def show_first(reference, generated):
    print("First mismatch:", file=sys.stderr)
    for label, row in (("Reference", reference), ("Generated", generated)):
        if row is None:
            print(f"  {label}: <missing>", file=sys.stderr)
        else:
            print(f"  {label} line {row.line}: caa={row.fields[0]} "
                  f"asn={row.fields[3]} tst={row.fields[4]}", file=sys.stderr)
    if reference and generated:
        for name, expected, actual in zip(FIELDS, reference.fields, generated.fields):
            if expected != actual:
                print(f"  {name}: expected={expected!r} generated={actual!r}", file=sys.stderr)


def compare(reference, generated):
    aligned = missing = extra = 0
    mismatches = dict.fromkeys(FIELDS, 0)
    first = None
    ref, got = next(reference, None), next(generated, None)
    while ref or got:
        # Advance only the earlier stream on a gap to avoid cascading mismatches.
        if not got or (ref and ref.caa < got.caa):
            missing += 1
            first = first or (ref, None)
            ref = next(reference, None)
        elif not ref or got.caa < ref.caa:
            extra += 1
            first = first or (None, got)
            got = next(generated, None)
        else:
            aligned += 1
            if ref.fields != got.fields:
                first = first or (ref, got)
                for name, expected, actual in zip(FIELDS, ref.fields, got.fields):
                    if expected != actual:
                        mismatches[name] += 1
            ref, got = next(reference, None), next(generated, None)

    print(f"Reference rows: {aligned + missing}\nGenerated rows: {aligned + extra}")
    print(f"Aligned: {aligned}  Missing: {missing}  Extra: {extra}")
    print("Field mismatches on aligned rows:")
    for name, count in mismatches.items():
        print(f"  {name:<8} {count}")
    if first:
        show_first(*first)
        return 1
    print("PASS")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", metavar="REFERENCE.csv")
    parser.add_argument("generated", metavar="GENERATED.csv")
    args = parser.parse_args()
    try:
        with open(args.reference, encoding="utf-8-sig", newline="") as reference, \
             open(args.generated, encoding="utf-8-sig", newline="") as generated:
            try:
                return compare(rows_by_caa(reference), rows_by_caa(generated))
            except UnorderedCAA:
                reference.seek(0)
                generated.seek(0)
                return compare(rows_by_caa(reference, reorder=True),
                               rows_by_caa(generated, reorder=True))
    except (OSError, ValueError) as error:
        print(f"Input error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
