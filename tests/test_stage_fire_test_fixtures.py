import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest
import stage_fire_test_fixtures as staging
import yaml
from netCDF4 import Dataset
from stage_fire_test_fixtures import _crop_netcdf, _verified_source, _windows


def test_crop_preserves_raw_values_and_metadata(tmp_path):
    source = tmp_path / "source.nc"
    output = tmp_path / "crop.nc"
    with Dataset(source, "w") as data:
        data.title = "original"
        for name, length in (
            ("grid_yt", 3),
            ("grid_xt", 4),
            ("grid_y", 4),
            ("grid_x", 5),
        ):
            data.createDimension(name, length)
        values = data.createVariable(
            "emissions", "i2", ("grid_yt", "grid_xt"), fill_value=-99
        )
        values.scale_factor = 0.5
        values.units = "kg"
        values.set_auto_maskandscale(False)
        values[:] = np.arange(12, dtype="i2").reshape(3, 4)
        edges = data.createVariable("edge", "i4", ("grid_y", "grid_x"))
        edges[:] = np.arange(20).reshape(4, 5)

    _crop_netcdf(source, output, _windows([1, 1, 2, 2], rave=True))

    with Dataset(output) as data:
        assert data.title == "original"
        assert tuple(
            len(data.dimensions[name])
            for name in ("grid_yt", "grid_xt", "grid_y", "grid_x")
        ) == (2, 2, 3, 3)
        values = data.variables["emissions"]
        assert values._FillValue == -99
        assert values.scale_factor == pytest.approx(0.5)
        assert values.units == "kg"
        values.set_auto_maskandscale(False)
        np.testing.assert_array_equal(values[:], [[5, 6], [9, 10]])
        np.testing.assert_array_equal(
            data.variables["edge"][:], [[6, 7, 8], [11, 12, 13], [16, 17, 18]]
        )

    with pytest.raises(ValueError, match="outside source grid"):
        _crop_netcdf(source, tmp_path / "invalid.nc", _windows([2, 3, 2, 2], rave=True))


def test_source_verification_rejects_missing_and_changed_content(tmp_path):
    with pytest.raises(FileNotFoundError):
        _verified_source(tmp_path, "missing.nc", "", "unused", download=False)
    (tmp_path / "changed.nc").write_bytes(b"changed")
    with pytest.raises(ValueError, match="SHA256 mismatch"):
        _verified_source(tmp_path, "changed.nc", "", "incorrect", download=False)


def test_existing_fixture_requires_overwrite(tmp_path):
    output = tmp_path / "output"
    output.mkdir()
    existing = output / "RAVE-v2r0-crop.nc"
    existing.write_bytes(b"keep")
    script = Path(__file__).resolve().parents[1] / "scripts/stage_fire_test_fixtures.py"
    result = subprocess.run(
        [
            sys.executable,
            str(script),
            "--source-dir",
            str(tmp_path),
            "--output-dir",
            str(output),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode != 0
    assert "fixture already exists" in result.stderr
    assert existing.read_bytes() == b"keep"


def test_disagreeing_manifests_fail_before_download(tmp_path, monkeypatch):
    manifest = yaml.safe_load(staging.FIXTURE_MANIFEST.read_text())
    manifest["fixtures"][0]["source_sha256"] = "0" * 64
    modified = tmp_path / "manifest.yaml"
    modified.write_text(yaml.safe_dump(manifest))
    monkeypatch.setattr(staging, "FIXTURE_MANIFEST", modified)
    monkeypatch.setattr(
        sys,
        "argv",
        [
            "stage_fire_test_fixtures.py",
            "--download",
            "--output-dir",
            str(tmp_path / "output"),
        ],
    )

    with pytest.raises(ValueError, match="RAVE fixture and source manifests disagree"):
        staging.main()
    assert not (tmp_path / "output").exists()
