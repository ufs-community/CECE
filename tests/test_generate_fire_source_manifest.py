import hashlib
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

SCRIPT = (
    Path(__file__).resolve().parents[1] / "scripts" / "generate_fire_source_manifest.py"
)


def _run(directory, output, source, *times):
    return subprocess.run(
        [
            sys.executable,
            str(SCRIPT),
            "--input_source",
            source,
            "--input_path",
            str(directory),
            "--output",
            str(output),
            *times,
        ],
        capture_output=True,
        text=True,
        check=False,
    )


def _file(directory, product, version, start, end, created, content=b"fire"):
    path = directory / f"{product}_{version}_blend_s{start}_e{end}_c{created}.nc"
    path.write_bytes(content)
    return path


@pytest.mark.parametrize(
    "source,version", [("gbbepx-v4r0", "v4r0"), ("gbbepx_v5", "v5r0")]
)
def test_daily_manifest_range_and_paths(tmp_path, source, version):
    inputs = tmp_path / "input # files"
    inputs.mkdir()
    files = [
        _file(
            inputs,
            "GBBEPx-all01GRID",
            version,
            "202606300000000",
            "202606302359590",
            "202607010134090",
            b"first",
        ),
        _file(
            inputs,
            "GBBEPx-all01GRID",
            version,
            "202607010000000",
            "202607012359590",
            "202607020134090",
            b"second",
        ),
    ]
    output = tmp_path / "sources.yaml"

    result = _run(
        inputs, output, source, "--start", "202606300000", "--end", "202607020000"
    )

    assert result.returncode == 0, result.stderr
    manifest = yaml.safe_load(output.read_text())
    assert manifest["schema_version"] == 1
    first, second = manifest["sources"]
    assert first["adapter_id"] == f"gbbepx-{version}"
    assert first["interval_start"] == "2026-06-30T00:00:00Z"
    assert first["interval_end"] == second["interval_start"] == "2026-07-01T00:00:00Z"
    assert second["interval_end"] == "2026-07-02T00:00:00Z"
    assert first["available_at"] == first["acquired_at"] == "2026-07-01T01:34:09Z"
    assert [entry["local_path"] for entry in manifest["sources"]] == [
        str(p) for p in files
    ]
    assert first["content_sha256"] == hashlib.sha256(files[0].read_bytes()).hexdigest()


def test_hourly_explicit_times(tmp_path):
    for hour in ("00", "01"):
        _file(
            tmp_path,
            "RAVE-HrlyEmiss-13km",
            "v2r0",
            f"20260701{hour}00000",
            f"20260701{hour}59590",
            "202607010302170",
        )
    output = tmp_path / "sources.yaml"
    result = _run(
        tmp_path, output, "rave-v2r0", "--time_range", "202607010000", "202607010100"
    )
    assert result.returncode == 0, result.stderr
    first, second = yaml.safe_load(output.read_text())["sources"]
    assert first["source_id"] == "rave-v2r0-20260701-hour-00"
    assert first["interval_end"] == second["interval_start"] == "2026-07-01T01:00:00Z"


def test_nonzero_tenth_in_creation_time(tmp_path):
    _file(
        tmp_path,
        "RAVE-HrlyEmiss-13km",
        "v2r0",
        "202607010000000",
        "202607010059590",
        "202607010202027",
    )
    output = tmp_path / "sources.yaml"
    result = _run(tmp_path, output, "rave-v2r0", "--time_range", "202607010000")
    assert result.returncode == 0, result.stderr
    assert (
        yaml.safe_load(output.read_text())["sources"][0]["available_at"]
        == "2026-07-01T02:02:02Z"
    )


@pytest.mark.parametrize(
    "times, message",
    [
        (["--start", "202606300000"], "provide both"),
        (["--start", "202606300000", "--end", "202606300000"], "whole, positive"),
        (["--start", "202606300000", "--end", "202606301200"], "whole, positive"),
        (["--time_range", "202606300100"], "00:00 UTC"),
        (["--time_range", "202606300000", "202606300000"], "unique"),
        (
            ["--time_range", "202606300000", "--start", "202606300000"],
            "cannot be combined",
        ),
        (["--time_range", "202602300000"], "invalid timestamp"),
    ],
)
def test_invalid_arguments_do_not_write_manifest(tmp_path, times, message):
    output = tmp_path / "sources.yaml"
    result = _run(tmp_path, output, "gbbepx-v5r0", *times)
    assert result.returncode != 0
    assert message in result.stderr
    assert not output.exists()


def test_missing_or_ambiguous_source_preserves_output(tmp_path):
    output = tmp_path / "sources.yaml"
    output.write_text("existing")
    args = ("--start", "202606300000", "--end", "202607010000")
    assert _run(tmp_path, output, "gbbepx-v5r0", *args).returncode != 0
    for created in ("202607010100000", "202607010200000"):
        _file(
            tmp_path,
            "GBBEPx-all01GRID",
            "v5r0",
            "202606300000000",
            "202606302359590",
            created,
        )
    result = _run(tmp_path, output, "gbbepx-v5r0", *args)
    assert result.returncode != 0
    assert "found 2" in result.stderr
    assert output.read_text() == "existing"


def test_rejects_mismatched_filename_interval(tmp_path):
    _file(
        tmp_path,
        "GBBEPx-all01GRID",
        "v5r0",
        "202606300000000",
        "202606301159590",
        "202607010100000",
    )
    output = tmp_path / "sources.yaml"
    result = _run(tmp_path, output, "gbbepx-v5r0", "--time_range", "202606300000")
    assert result.returncode != 0
    assert "product end does not match" in result.stderr
    assert not output.exists()
