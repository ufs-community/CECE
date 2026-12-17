#!/usr/bin/env python3
"""Generate a CECE fire source manifest from local NOAA product files."""

import argparse
import hashlib
import re
from datetime import datetime, timedelta
from pathlib import Path

import yaml

PRODUCTS = {
    "gbbepx-v4r0": ("GBBEPx-all01GRID", "v4r0", timedelta(days=1), "day"),
    "gbbepx-v5r0": ("GBBEPx-all01GRID", "v5r0", timedelta(days=1), "day"),
    "rave-v2r0": ("RAVE-HrlyEmiss-13km", "v2r0", timedelta(hours=1), "hour"),
}
ALIASES = {"gbbepx_v4": "gbbepx-v4r0", "gbbepx_v5": "gbbepx-v5r0"}
TIME_FORMAT = "%Y%m%d%H%M"
UTC_FORMAT = "%Y-%m-%dT%H:%M:%SZ"


def parse_time(value):
    if not re.fullmatch(r"\d{12}", value):
        raise argparse.ArgumentTypeError("timestamps must use YYYYMMDDHHMM")
    try:
        return datetime.strptime(value, TIME_FORMAT)
    except ValueError as error:
        raise argparse.ArgumentTypeError(f"invalid timestamp {value!r}") from error


def file_hash(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def make_source(directory, adapter, timestamp):
    product, version, interval, unit = PRODUCTS[adapter]
    stamp = timestamp.strftime(TIME_FORMAT)
    prefix = f"{product}_{version}_blend"
    matches = sorted(directory.glob(f"{prefix}_s{stamp}*.nc"))
    if len(matches) != 1:
        raise ValueError(
            f"expected exactly one {adapter} file for {stamp} in {directory}, "
            f"found {len(matches)}"
        )
    path = matches[0]
    match = re.fullmatch(
        re.escape(prefix) + r"_s(\d{15})_e(\d{15})_c(\d{15})\.nc", path.name
    )
    if match is None:
        raise ValueError(f"invalid product filename: {path.name}")
    try:
        start = datetime.strptime(match[1][:14], "%Y%m%d%H%M%S")
        end = datetime.strptime(match[2][:14], "%Y%m%d%H%M%S")
        created = datetime.strptime(match[3][:14], "%Y%m%d%H%M%S")
    except ValueError as error:
        raise ValueError(
            f"invalid timestamp in product filename: {path.name}"
        ) from error
    if start != timestamp:
        raise ValueError(
            f"product start does not match requested timestamp: {path.name}"
        )
    if end != start + interval - timedelta(seconds=1):
        raise ValueError(
            f"product end does not match the expected interval: {path.name}"
        )
    return {
        "source_id": f"{adapter}-{stamp[:8]}-{unit}-{stamp[8:10]}",
        "adapter_id": adapter,
        "product_id": product,
        "product_version": version,
        "algorithm_version": version,
        "variant": "unscaled",
        "chemistry_state": "bulk",
        "interval_start": start.strftime(UTC_FORMAT),
        "interval_end": (start + interval).strftime(UTC_FORMAT),
        "acquired_at": created.strftime(UTC_FORMAT),
        "available_at": created.strftime(UTC_FORMAT),
        "local_path": str(path.resolve()),
        "content_sha256": file_hash(path),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--input_source",
        required=True,
        choices=[*PRODUCTS, *ALIASES],
        help="Product adapter (gbbepx_v4 and gbbepx_v5 are aliases)",
    )
    parser.add_argument(
        "--input_path", required=True, type=Path, help="Product directory"
    )
    parser.add_argument(
        "--start", type=parse_time, help="Inclusive UTC start (YYYYMMDDHHMM)"
    )
    parser.add_argument(
        "--end", type=parse_time, help="Exclusive UTC end (YYYYMMDDHHMM)"
    )
    parser.add_argument(
        "--time_range",
        nargs="+",
        type=parse_time,
        help="Individual UTC timestamps (YYYYMMDDHHMM)",
    )
    parser.add_argument(
        "--output", required=True, type=Path, help="Output source manifest"
    )
    args = parser.parse_args()

    adapter = ALIASES.get(args.input_source, args.input_source)
    interval = PRODUCTS[adapter][2]
    if args.time_range is not None:
        if args.start is not None or args.end is not None:
            parser.error("--time_range cannot be combined with --start or --end")
        timestamps = args.time_range
    else:
        if args.start is None or args.end is None:
            parser.error("provide both --start and --end, or --time_range")
        duration = args.end - args.start
        if duration <= timedelta(0) or duration % interval:
            parser.error(
                "the range must contain a whole, positive number of product intervals"
            )
        timestamps = [
            args.start + index * interval for index in range(duration // interval)
        ]

    if len(set(timestamps)) != len(timestamps):
        parser.error("timestamps must be unique")
    if any(
        t.minute != 0 or (interval == timedelta(days=1) and t.hour != 0)
        for t in timestamps
    ):
        parser.error(
            "GBBEPx timestamps must be at 00:00 UTC and RAVE timestamps on the hour"
        )
    if not args.input_path.is_dir():
        parser.error(f"input directory does not exist: {args.input_path}")

    try:
        sources = [make_source(args.input_path, adapter, time) for time in timestamps]
        with args.output.open("w", encoding="utf-8") as output:
            yaml.safe_dump(
                {"schema_version": 1, "sources": sources}, output, sort_keys=False
            )
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"Generated {args.output} with {len(sources)} sources")


if __name__ == "__main__":
    main()
