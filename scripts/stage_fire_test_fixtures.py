#!/usr/bin/env python3
"""Recreate real-product fire test crops from checksum-pinned NOAA sources."""

from __future__ import annotations

import argparse
import shutil
import tempfile
from pathlib import Path
from urllib.request import urlopen

import yaml
from generate_fire_source_manifest import file_hash
from netCDF4 import Dataset

ROOT = Path(__file__).resolve().parents[1]
SAMPLE_MANIFEST = ROOT / "data/fire/product_samples_manifest.yaml"
SERIES_MANIFEST = ROOT / "tests/data/fire/product_samples/rave-24h-manifest.yaml"
FIXTURE_MANIFEST = ROOT / "tests/data/fire/product_samples/manifest.yaml"


def _read_manifest(path: Path) -> dict:
    with path.open(encoding="utf-8") as stream:
        return yaml.safe_load(stream)


def _verified_source(
    directory: Path, filename: str, url: str, expected_hash: str, *, download: bool
) -> Path:
    path = directory / filename
    if not path.is_file() and download:
        print(f"Downloading {filename}", flush=True)
        with urlopen(url, timeout=120) as response, path.open("wb") as stream:
            shutil.copyfileobj(response, stream)
    if not path.is_file():
        raise FileNotFoundError(f"source product not found: {path}")
    if file_hash(path) != expected_hash:
        raise ValueError(f"source product SHA256 mismatch: {path}")
    return path


def _crop_netcdf(source: Path, output: Path, slices: dict[str, slice]) -> None:
    """Copy all metadata and raw values, cropping named source dimensions."""
    with Dataset(source) as src, Dataset(output, "w", format="NETCDF4") as dst:
        if src.groups:
            raise ValueError(f"nested NetCDF groups are not supported: {source}")
        for name, window in slices.items():
            if (
                name not in src.dimensions
                or window.start < 0
                or window.stop > len(src.dimensions[name])
            ):
                raise ValueError(
                    f"crop window for {name} is outside source grid: {source}"
                )
        dst.setncatts({name: src.getncattr(name) for name in src.ncattrs()})
        for name, dimension in src.dimensions.items():
            length = (
                slices[name].stop - slices[name].start
                if name in slices
                else len(dimension)
            )
            dst.createDimension(name, None if dimension.isunlimited() else length)
        for name, variable in src.variables.items():
            attributes = {key: variable.getncattr(key) for key in variable.ncattrs()}
            fill_value = attributes.pop("_FillValue", None)
            copied = dst.createVariable(
                name, variable.datatype, variable.dimensions, fill_value=fill_value
            )
            copied.setncatts(attributes)
            variable.set_auto_maskandscale(False)
            copied.set_auto_maskandscale(False)
            selection = tuple(
                slices.get(dim, slice(None)) for dim in variable.dimensions
            )
            copied[...] = variable[selection] if selection else variable[...]


def _windows(window: list[int], *, rave: bool) -> dict[str, slice]:
    y, x, height, width = window
    if min(y, x) < 0 or min(height, width) <= 0:
        raise ValueError(
            "fixture window must have nonnegative offsets and positive dimensions"
        )
    if rave:
        return {
            "grid_yt": slice(y, y + height),
            "grid_xt": slice(x, x + width),
            "grid_y": slice(y, y + height + 1),
            "grid_x": slice(x, x + width + 1),
        }
    return {"Latitude": slice(y, y + height), "Longitude": slice(x, x + width)}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    source_group = parser.add_mutually_exclusive_group(required=True)
    source_group.add_argument(
        "--source-dir", type=Path, help="Directory containing original NOAA files"
    )
    source_group.add_argument(
        "--download", action="store_true", help="Download original files from NOAA"
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        required=True,
        help="Directory for generated fixture files",
    )
    parser.add_argument(
        "--overwrite", action="store_true", help="Replace existing generated fixtures"
    )
    args = parser.parse_args()

    sample = _read_manifest(SAMPLE_MANIFEST)
    fixtures = _read_manifest(FIXTURE_MANIFEST)["fixtures"]
    series = _read_manifest(SERIES_MANIFEST)
    by_id = {entry["id"]: entry for entry in fixtures}
    if len(by_id) != len(fixtures) or set(by_id) != {
        "rave-v2r0-crop",
        "gbbepx-v4r0-crop",
        "gbbepx-v4r0-dateline-crop",
    }:
        raise ValueError(
            "fixture manifest must contain the three expected unique crop IDs"
        )
    rave = by_id["rave-v2r0-crop"]
    rave_sources = [
        entry
        for entry in series["fixtures"]
        if entry["hour_utc"] == rave["interval"]["start"]
    ]
    if (
        len(rave_sources) != 1
        or rave_sources[0]["source_sha256"] != rave["source_sha256"]
        or rave["source_sha256"] != sample["rave_sample"]["content_sha256"]
    ):
        raise ValueError("RAVE fixture and source manifests disagree")
    for fixture_id in ("gbbepx-v4r0-crop", "gbbepx-v4r0-dateline-crop"):
        if (
            by_id[fixture_id]["source_sha256"]
            != sample["gbbepx_sample"]["content_sha256"]
        ):
            raise ValueError(f"{fixture_id} and source manifest disagree")
    paths = [entry["path"] for entry in fixtures] + [
        entry["path"] for entry in series["fixtures"]
    ]
    if len(paths) != len(set(paths)):
        raise ValueError("fixture output paths must be unique")
    output = args.output_dir.resolve()
    existing = [output / name for name in paths if (output / name).exists()]
    if existing and not args.overwrite:
        parser.error(
            f"fixture already exists: {existing[0]}; pass --overwrite to replace it"
        )
    output.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="cece-fire-sources-") as temporary:
        source_dir = Path(temporary) if args.download else args.source_dir.resolve()
        for entry in series["fixtures"]:
            filename = entry["source_filename"]
            source = _verified_source(
                source_dir,
                filename,
                series["source_directory"].rstrip("/") + "/" + filename,
                entry["source_sha256"],
                download=args.download,
            )
            target = output / entry["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            _crop_netcdf(
                source, target, _windows(series["source_window_yx"], rave=True)
            )
            if entry["hour_utc"] == rave["interval"]["start"]:
                _crop_netcdf(
                    source,
                    output / rave["path"],
                    _windows(rave["source_window_yx"], rave=True),
                )

        product = sample["gbbepx_sample"]
        url = product["source_url"]
        source = _verified_source(
            source_dir,
            url.rsplit("/", 1)[-1],
            url,
            product["content_sha256"],
            download=args.download,
        )
        for fixture_id in ("gbbepx-v4r0-crop", "gbbepx-v4r0-dateline-crop"):
            entry = by_id[fixture_id]
            _crop_netcdf(
                source,
                output / entry["path"],
                _windows(entry["source_window_yx"], rave=False),
            )

    print(f"Staged {len(paths)} fire fixtures in {output}")


if __name__ == "__main__":
    main()
