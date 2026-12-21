#!/usr/bin/env python3
"""List generated Snapshot rows whose caa is absent or over-repeated in a reference file."""

import argparse
import csv
import sys
from collections import Counter, defaultdict


def read_snapshots(path):
    rows = []
    with open(path, encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        if reader.fieldnames is None or "caa" not in reader.fieldnames:
            raise ValueError(f"{path}: missing caa column")
        for line, row in enumerate(reader, 2):
            value = row.get("caa")
            if value is None or not value.isascii() or not value.isdigit():
                raise ValueError(f"{path}:{line}: invalid caa {value!r}")
            rows.append((line, int(value), row))
    return rows


def main():
    parser = argparse.ArgumentParser(
        description="List generated Snapshot rows with a caa missing from the reference."
    )
    parser.add_argument("reference", metavar="REFERENCE.csv")
    parser.add_argument("generated", metavar="GENERATED.csv")
    parser.add_argument("--details", metavar="DETAILS.csv")
    args = parser.parse_args()

    try:
        reference = read_snapshots(args.reference)
        generated = read_snapshots(args.generated)
        reference_counts = Counter(row[1] for row in reference)
        generated_seen = Counter()
        extra = []
        for line, caa, row in generated:
            generated_seen[caa] += 1
            if generated_seen[caa] > reference_counts[caa]:
                extra.append((line, caa, row))

        reference_by_caa = defaultdict(list)
        generated_by_caa = defaultdict(list)
        for line, caa, _ in reference:
            reference_by_caa[caa].append(line)
        for line, caa, _ in generated:
            generated_by_caa[caa].append(line)
        missing = sum(
            max(reference_counts[caa] - generated_seen[caa], 0)
            for caa in reference_counts
        )

        print(f"reference_rows={len(reference)}")
        print(f"generated_rows={len(generated)}")
        print(f"extra_generated_rows={len(extra)}")
        print(f"missing_generated_rows={missing}")
        print(f"reference_unique_caa={len(reference_counts)}")
        print(f"generated_unique_caa={len(generated_seen)}")
        for line, caa, row in extra:
            print(
                f"extra generated_line={line} caa={caa} "
                f"sno={row.get('sno', '')} asn={row.get('asn', '')} tst={row.get('tst', '')}"
            )

        if args.details:
            with open(args.details, "w", encoding="utf-8", newline="") as output:
                writer = csv.DictWriter(
                    output,
                    fieldnames=[
                        "generated_line",
                        "caa",
                        "sno",
                        "asn",
                        "tst",
                        "reference_lines_for_caa",
                        "generated_lines_for_caa",
                    ],
                    lineterminator="\n",
                )
                writer.writeheader()
                for line, caa, row in extra:
                    writer.writerow(
                        {
                            "generated_line": line,
                            "caa": caa,
                            "sno": row.get("sno", ""),
                            "asn": row.get("asn", ""),
                            "tst": row.get("tst", ""),
                            "reference_lines_for_caa": "|".join(
                                str(value) for value in reference_by_caa[caa]
                            ),
                            "generated_lines_for_caa": "|".join(
                                str(value) for value in generated_by_caa[caa]
                            ),
                        }
                    )
            print(f"details={args.details}")
    except (OSError, ValueError, csv.Error) as error:
        print(f"find_extra_snapshot_caa: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
