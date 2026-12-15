# %% [markdown]
# # GFS-forced FENGSHA mineral dust emission in CECE
#
# The real-data twin of [`fengsha.ipynb`](./fengsha.ipynb). Every FENGSHA input comes from a
# named GFS GRIB field (decoded by [MONETIO](https://github.com/noaa-oar-arl/monetio)) or from
# the NESDIS soil / Baker `feff` climatologies, on a global 1° grid. Design, provenance and
# caveats: `docs/superpowers/specs/2026-11-04-gfs-monetio-fengsha-design.md`.
#
# This notebook is a **data-path test, not a dust forecast**: GFS supplies no lake fraction,
# and vegetation comes from the monthly LAI sheet (not GFS); the static sediment-supply map is
# not used (supply limitation is partly baked into the threshold and drag-partition
# climatologies — §7), so the numbers show that real meteorology can drive the scheme — not a
# measured emission inventory.
#
# ## 0. Run me in the container
#
# Launch with `docs/notebooks/gfs-docker.sh` (kernel `cece-gfs`). The host kernel cannot work:
# conda-forge caps `grib2io` at Python 3.13 on osx-arm64 while the host CECE build is 3.14.

# %%
import os
import sys


def _repo_root(start):
    """The checkout that holds docs/notebooks and CMakeLists.txt, from any starting directory.

    A notebook kernel does not necessarily start in the repository root: JupyterLab starts it in
    the notebook's own directory (docs/notebooks), and nbconvert does the same. Resolving the root
    by walking up means the config, climatology and cache paths below are correct either way,
    without an environment variable.
    """
    probe = os.path.abspath(start)
    while True:
        if os.path.isdir(os.path.join(probe, "docs", "notebooks")) and os.path.isfile(
            os.path.join(probe, "CMakeLists.txt")
        ):
            return probe
        parent = os.path.dirname(probe)
        if parent == probe:
            return os.path.abspath(start)
        probe = parent


REPO = "/work" if os.path.isdir("/work/docs/notebooks") else _repo_root(os.getcwd())
# Pick the first candidate that exists and make it win outright. Reordering inserts is not enough:
# PYTHONPATH already puts /cache/build/src/python in sys.path *behind* the script directory, so a
# `not in sys.path` guard skips re-inserting it and the repo's stale host build tree
# (build/src/python, bind-mounted at /work) lands at the front and shadows the container bindings
# with a 3.14-macos `_cece_core` -- a circular-import ImportError that only appears in the container.
# The REPO-absolute spelling comes first so a kernel started in docs/notebooks still finds the
# native build (Gaea C6 builds into build/), not only the container's /cache copy.
_CECE_PATHS = ("/cache/build/src/python", os.path.join(REPO, "build", "src", "python"),
               "build/src/python")
_CECE_PATH = next((_p for _p in _CECE_PATHS if os.path.isdir(_p)), None)
if _CECE_PATH:
    sys.path = [_p for _p in sys.path if _p not in _CECE_PATHS]
    sys.path.insert(0, _CECE_PATH)

import numpy as np  # noqa: E402
import xarray as xr  # noqa: E402
from pathlib import Path  # noqa: E402
from datetime import datetime, timedelta  # noqa: E402

import cece  # noqa: E402
from cece import Grid, Model  # noqa: E402
from cece.preparation import regrid_rectilinear  # noqa: E402
import monetio  # noqa: E402

# No environment variables anywhere in this notebook: the scientific case is CECE YAML
# (docs/notebooks/fengsha_gfs_*.yaml) and the container paths are literals. The bindings
# bootstrap above and this cache choice are the only host/container difference, and both
# degrade to the repository-relative path so a plain `python fengsha_gfs.py` from a checkout works.
CACHE = "/cache/gfs" if os.path.isdir("/cache") else os.path.join(REPO, "cache", "gfs")
print(f"python  {sys.version.split()[0]}  {sys.executable}")
print(f"cece    {cece.__file__}")
print(f"monetio {monetio.__version__}")
print(f"repo    {REPO}")
print(f"cache   {CACHE}")

# %% [markdown]
# ## 1. Configuration
#
# The scheme is configured exactly the way a CECE run configures it: two standard YAML files,
# `fengsha_gfs_kok.yaml` (Kok et al. 2014a brittle fragmentation) and `fengsha_gfs_webb.yaml`
# (Webb et al. 2020 saltation flux), each with a `driver:` cycle and one `physics_schemes`
# entry. `Model` hands the scheme options to the C++ parser as YAML text either way
# (`src/python/model.py` serializes them with `yaml.safe_dump`), so a file and a dict are the
# same path -- the file is just reviewable, and it is what a driver run would read.
# Their `driver:` blocks must be identical, so one cycle governs both branches; the assert
# below is what proves it. Nothing here reads an environment variable.
# `monetio.load` needs both filter keys: without `productDefinitionTemplateNumber` the GRIB
# reader refuses a cube that mixes instantaneous and accumulation records. One file per read
# because merged files keep the first file's scalar `validDate`/`leadTime`.

# %%
# The archive helper is imported here, not in section 2, because the case check below needs its
# product table: the grid shape a product implies is part of the case, not a detail of decoding.
sys.path.insert(0, os.path.join(REPO, "docs", "notebooks"))
import gfs_docker_data as gdata  # noqa: E402

CONFIG_FILES = {"brittle": "fengsha_gfs_kok.yaml", "webb": "fengsha_gfs_webb.yaml"}
CFG = {name: cece.load_config(os.path.join(REPO, "docs", "notebooks", fname))
       for name, fname in CONFIG_FILES.items()}
SCHEME_OPTIONS = {name: dict(cfg.physics_schemes[0].options) for name, cfg in CFG.items()}
DRIVER = CFG["brittle"].driver
DT = float(DRIVER.timestep_seconds)
_start, _end = datetime.fromisoformat(DRIVER.start_time), datetime.fromisoformat(DRIVER.end_time)

CASE = {
    "product": "pgrb2.0p25",
    "leads": [0, 3],
    "thresholds": ["uthres", "uthres_sg"],
    "cache_dir": CACHE,
    "climo_dir": REPO,
}
# The only GFS cycles that exist. 03/09/15/21 UTC return 404 in the archive, so a 3-hourly series
# is built from a lead, not from a cycle: 00z f003 *is* 03 UTC.  (Verified with a HEAD request on
# gfs.20260715/{00,03,06,09,12,15,18,21}/atmos/gfs.tHHz.pgrb2.0p25.f000:
# 00/06/12/18 -> 200, 03/09/15/21 -> 404.)
CYCLES = (0, 6, 12, 18)
SURFACE_FILTER = {"typeOfFirstFixedSurface": 1, "productDefinitionTemplateNumber": 0}
SOIL_FILTER = {"typeOfFirstFixedSurface": 106, "productDefinitionTemplateNumber": 0}
SENTINEL = 900.0  # NESDIS writes 999 into uthres/uthres_sg; anything >= this is "no data"
R_EARTH = 6.371e6
KDRY = 287.04  # dry air gas constant, J kg-1 K-1 -> rho = p / (KDRY * T)

assert DT > 0, "driver.timestep_seconds must be positive"
assert _start < _end, "driver.start_time must precede end_time"
assert DT % 3600 == 0 and DT // 3600 in (3, 6), "the window must step by 3 or 6 hours"
assert CASE["leads"] == sorted(set(CASE["leads"])), "leads must be unique and ascending"
assert set(CASE["thresholds"]) <= {"uthres", "uthres_sg"}, "unknown threshold set"
assert CASE["product"] in gdata.PRODUCTS, f"unknown product {CASE['product']}"
for _name, _cfg in CFG.items():
    _result = _cfg.validate()
    assert _result.is_valid, (_name, _result.errors)
    assert SCHEME_OPTIONS[_name]["use_brittle_impaction"] is (_name == "brittle"), _name
assert CFG["brittle"].driver == CFG["webb"].driver, "the two configs disagree about the cycle"
# Option *values* include lists, so compare (key, value) pairs with the list entries made
# hashable; the flux-formulation keys are the only allowed difference between the two files.
_SKIP = {"use_brittle_impaction", "alpha", "gamma", "kvhmax"}


# Every valid time in the driver window, expressed as the (cycle, lead) that produces it.  This
# is the whole case definition: widen start_time/end_time in both YAML files and the sample list
# follows, which is why a month of July needs no code change.
def _sample_specs(start, end, step_s):
    specs, t = [], start
    while t <= end:
        # 03 UTC comes from the 00z cycle at f003, 09 from 06z, and so on.
        cycle = t.replace(hour=t.hour - t.hour % 6, minute=0, second=0)
        specs.append({"cycle": cycle, "lead": t.hour % 6, "valid": t})
        t = t + timedelta(seconds=step_s)
    return specs


SAMPLES = _sample_specs(_start, _end, DT)
assert SAMPLES and SAMPLES[0]["valid"] == _start and SAMPLES[-1]["valid"] == _end
assert all(s["cycle"].hour in CYCLES for s in SAMPLES), "a sample maps to a cycle GFS never runs"
assert all(s["lead"] in CASE["leads"] for s in SAMPLES), "a sample needs a lead the case excludes"
assert len({s["valid"] for s in SAMPLES}) == len(SAMPLES), "duplicate valid times in the window"

_b_on, _b_off = SCHEME_OPTIONS["brittle"], SCHEME_OPTIONS["webb"]


def _pairs(_o):
    return {(k, tuple(v) if isinstance(v, list) else v) for k, v in _o.items() if k not in _SKIP}


assert _pairs(_b_on) == _pairs(_b_off), "the two configs must differ only in the flux formulation"
# the Webb file pins its branch's constants; they must equal the C++ defaults (hpp:40-42) that
# the brittle file leaves unset, otherwise "identical forcing" would be a false claim.
assert (_b_on.get("alpha", 1.0), _b_on.get("gamma", 1.0), _b_on.get("kvhmax", 2.45e-4)) == (
    _b_off["alpha"], _b_off["gamma"], _b_off["kvhmax"]), "Webb-branch constants drifted"
print(f"case    {_start:%Y-%m-%d %H:%M} .. {_end:%Y-%m-%d %H:%M}  {len(SAMPLES)} samples at "
      f"{DT / 3600:.0f}-hourly  product {CASE['product']}")
print(f"cycles  {','.join(str(c) for c in CYCLES)}z with leads {CASE['leads']} "
      f"(the off hours come from a lead, not a cycle)")
for _name in CONFIG_FILES:
    print(f"flux    {_name:<8} {CONFIG_FILES[_name]:<22} "
          f"use_brittle_impaction={SCHEME_OPTIONS[_name]['use_brittle_impaction']}")



# %% [markdown]
# ## 2. Read every sample through the Icechunk cache
#
# MONETIO hands back whatever GRIB shortNames the product carries, with `PRES/TMP/HGT` renamed to
# `pressure/temperature/height`. Rules that come from measurement, not from the docs:
#
# * the `productDefinitionTemplateNumber: 0` filter is mandatory, otherwise the reader raises
#   *"filter to a single typeOfFirstFixedSurface"* because accumulation and categorical records
#   (PDT 8) share the surface;
# * a file is decoded per cycle. Merging several files produces a correct `time` dimension but
#   copies the **first** file's scalar `validDate`/`leadTime`/`refDate` onto the whole cube, which
#   would mislabel every lead but the first. The asserts below detect that regression.
#
# A 0.25-degree GRIB is ~506 MB and costs ~15 s to decode, and GFS only publishes 00/06/12/18 UTC --
# the 03/09/15/21 files are 404 -- so a 3-hourly July is 248 samples of download-and-decode. That is
# why the decode is cached: `gfs_docker_data.load_gfs` writes the two MONETIO cubes to a local
# **Icechunk** store per (product, cycle, lead), and a repeat run opens the store instead. The store
# is ~30 MB against the 506 MB GRIB and reads in ~0.04 s, so the whole month can be re-analysed
# without touching the archive again.

# %%
import pandas as pd

SURFACE_NEEDED = ["FRICV", "GUST", "LAND", "SNOD", "HPBL", "SOTYP", "VEG", "pressure", "temperature"]
SOIL_NEEDED = ["SOILL", "TSOIL"]
GROUPS = {"surface": SURFACE_FILTER, "soil": SOIL_FILTER}
NY, NX = gdata.PRODUCTS[CASE["product"]]

# One entry per valid time. `load_gfs` decodes the GRIB the first time and then serves the
# Icechunk store, so a month of 0.25-degree samples pays the 15 s decode once per sample instead
# of once per run, and re-running this notebook over a warm cache is a chunk read either way.
SAMPLES_BY_TIME = {}
for spec in SAMPLES:
    cubes = gdata.load_gfs(
        CASE["cache_dir"], spec["cycle"].strftime("%Y%m%d"), spec["cycle"].hour, spec["lead"],
        GROUPS, product=CASE["product"], quiet=True,
    )
    surface, soil = cubes["surface"], cubes["soil"]
    valid = pd.Timestamp(str(np.datetime_as_string(np.asarray(surface.validDate.values), unit="s")))
    lead_s = int(np.asarray(surface.leadTime.values).astype("timedelta64[s]").astype(int))
    SAMPLES_BY_TIME[spec["valid"]] = {
        "spec": spec, "surf": surface, "soil": soil,
        "valid": valid, "lead_s": lead_s, "lead": spec["lead"],
    }

# %%
for key, sample in SAMPLES_BY_TIME.items():
    surf, soil, spec = sample["surf"], sample["soil"], sample["spec"]
    assert set(surf.dims) == {"y", "x"} and (surf.sizes["y"], surf.sizes["x"]) == (NY, NX), surf.dims
    missing = [n for n in SURFACE_NEEDED if n not in surf.data_vars]
    assert not missing, f"{key}: surface cube lacks {missing}"
    assert set(soil.dims) == {"level", "y", "x"} and soil.sizes["level"] == 4, soil.dims
    missing = [n for n in SOIL_NEEDED if n not in soil.data_vars]
    assert not missing, f"{key}: soil cube lacks {missing}"
    assert int(np.asarray(soil.valueOfFirstFixedSurface)[0]) == 0, "level 0 must be the 0-0.1 m layer"
    assert sample["lead_s"] == 3600 * spec["lead"], (key, sample["lead_s"])
    # The sample came from the cycle GFS actually ran; its own labels are what prove it.
    assert sample["valid"].to_pydatetime() == key, (key, sample["valid"])
    assert spec["cycle"] + timedelta(hours=spec["lead"]) == key, (key, spec["cycle"], spec["lead"])
first_sample = SAMPLES_BY_TIME[next(iter(SAMPLES_BY_TIME))]
FIRST_KEY = next(iter(SAMPLES_BY_TIME))
print(f"{len(SAMPLES_BY_TIME)} samples  {NY}x{NX} grid  "
      f"{len(first_sample['surf'].data_vars)} surface vars  "
      f"valid {min(SAMPLES_BY_TIME):%Y-%m-%d %H:%M} .. {max(SAMPLES_BY_TIME):%Y-%m-%d %H:%M}")

# %% [markdown]
# ## 3. Axes, model grid and climatology alignment
#
# GFS gives 2-D broadcast coordinates on `(y, x)` with latitudes descending from +90 and longitudes
# 0…359.75 at 0.25°. CECE wants monotonic 1-D `latitude`/`longitude`, so the axes are read off one
# row or column and the longitudes are rolled to −180…179.75 to overlap the climatologies.
#
# The climatology cells are 0.1° **centred** at ±0.05 from the whole-degree nodes; at 0.25° the
# model nodes sit at ±0.125, so a target cell is described by the nearest 0.1° source cell. It is
# nearest, **not** conservative: one climatology cell describes a model cell, not their area mean.

# %%
first = first_sample["surf"]
LAT1 = np.asarray(first.latitude, dtype=float)[:, 0]
LON_G = np.asarray(first.longitude, dtype=float)[0, :]
assert LAT1[0] == 90.0 and LAT1[-1] == -90.0 and np.all(np.diff(LAT1) < 0), "latitudes must descend"
ROLL = int(np.searchsorted(LON_G, 180.0))
LON1 = np.concatenate([LON_G[ROLL:] - 360.0, LON_G[:ROLL]])
# 0.25-degree nodes run 0..359.75 in 1440 steps, so the roll lands exactly at index 720.
assert LON_G[0] == 0.0 and abs(LON_G[-1] - (360.0 - 360.0 / NX)) < 1e-9, (LON_G[0], LON_G[-1])
assert ROLL == NX // 2, (ROLL, NX)
assert LON1[0] == -180.0 and np.all(np.diff(LON1) > 0), "roll broke monotonicity"
assert LON1[-1] == LON_G[ROLL - 1], (LON1[-1], LON_G[ROLL - 1])


def to_grid(value):
    """(y, x) field on the GFS scan -> DataArray on (latitude, longitude), NaN over ocean -> 0.

    Ocean NaN becomes 0 because §4 masks those columns out of the land mask anyway; keeping NaN
    here is not an option because CECE rejects non-finite inputs outright.
    """
    array = np.asarray(value, dtype=float)
    array = np.concatenate([array[:, ROLL:], array[:, :ROLL]], axis=-1)
    return xr.DataArray(
        array, dims=("latitude", "longitude"), coords={"latitude": LAT1, "longitude": LON1}
    ).fillna(0.0)


GRID = Grid.structured(longitude=LON1, latitude=LAT1)
expected_cols = NY * NX
assert GRID.dims == ("latitude", "longitude") and GRID.ncol == expected_cols, (GRID.dims, GRID.ncol)
assert len(LAT1) * len(LON1) == expected_cols
for key, sample in SAMPLES_BY_TIME.items():
    surf = sample["surf"]
    assert np.allclose(np.asarray(surf.latitude, dtype=float)[:, 0], LAT1), key
    assert np.allclose(np.asarray(surf.longitude, dtype=float)[0, :], LON_G), key
print(f"grid {GRID.dims} {len(LAT1)}x{len(LON1)} = {GRID.ncol} columns, lon {LON1[0]}…{LON1[-1]}")

# %%
# Land fraction per sample: the check that the longitude roll and the (y, x) -> (lat, lon) relabel
# did not scramble the field (a mix-up would change the percentage, not just its geography).
LAND_SHARE = {}
for key, sample in SAMPLES_BY_TIME.items():
    land = to_grid(sample["surf"].LAND)
    assert land.shape == (NY, NX) and bool(np.isfinite(land).all())
    LAND_SHARE[key] = 100 * float((np.asarray(land) > 0.5).mean())
print(f"land share {min(LAND_SHARE.values()):.3f}% .. {max(LAND_SHARE.values()):.3f}% of the globe "
      f"over {len(LAND_SHARE)} samples (static for a fixed LAND field)")

# %%
nesdis = xr.open_dataset(os.path.join(CASE["climo_dir"], "FENGSHA_2022_NESDIS_inputs_10km_v4.nc"))
baker = xr.open_dataset(
    os.path.join(CASE["climo_dir"], "FENGSHA_BakerMethod_2020_2026_monthlyclimo_new_new.nc")
)
vegsheet = xr.open_dataset(os.path.join(CASE["climo_dir"], "FENGSHA_GVF_LAI2.nc"))
assert {"clayfrac", "sandfrac", "uthres", "uthres_sg"} <= set(nesdis.data_vars), list(nesdis.data_vars)
assert set(baker.feff.sizes) == {"time", "lat", "lon"} and baker.sizes["time"] == 12
assert set(vegsheet.LAI.sizes) == {"time", "lat", "lon"} and vegsheet.sizes["time"] == 12


def climo(var, month=None):
    """NESDIS/Baker naming (lat/lon, optional time) -> (latitude, longitude) on the 0.1° grid."""
    # Conditional: `unusable` below can hand this arrays that are already renamed, and an
    # unconditional rename of lat/lon raises "not a variable or dimension in this dataset".
    da = var.rename({k: v for k, v in (("lat", "latitude"), ("lon", "longitude")) if k in var.dims}).astype(float)
    if "time" in da.dims:
        da = da.isel(time=month)
    return da.transpose("latitude", "longitude")


def nearest(da):
    """Explicit nearest alignment onto the model grid.

    999-sentinel and NaN cells are zeroed first: regrid_rectilinear rejects non-finite input, and a
    zeroed cell is only ever consumed by a column §4 has already masked out.
    """
    return regrid_rectilinear(da.where(np.isfinite(da) & (da < SENTINEL), 0.0), GRID, method="nearest")


MONTH = first_sample["valid"].month - 1
CLAY, SAND = nearest(climo(nesdis.clayfrac)), nearest(climo(nesdis.sandfrac))
UTHRES, UTHRES_SG = nearest(climo(nesdis.uthres)), nearest(climo(nesdis.uthres_sg))
FEFF = nearest(climo(baker.feff, month=MONTH))
# LAI goes to the scheme AS IS: the sheet already encodes its mask physically -- forest,
# wetland, urban and snow/ice are set to LAI = 3.0, and the kernel's f_v = min(VAI/0.6, 1)
# (Eq. 2.31.15) clamps that to fully vegetated, f_bare = 0. No driver-side remapping: the
# same field a C++/NUOPC driver would hand over works unchanged here. Values are all
# finite in [0, 3], so nearest() leaves every datum untouched.
LAI = nearest(climo(vegsheet.LAI, month=MONTH))
assert 0.0 <= float(LAI.min()) and float(LAI.max()) <= 3.0, "LAI sheet range changed"


def unusable(var, month=None):
    """0/1 "no data" mask for ONE source, nearest-aligned from that source's own grid.

    One source at a time, deliberately. The NESDIS sheet is 0.1° with cell nodes at ±0.95 and the
    Baker `feff` sheet sits on a different grid with nodes at ±0.975, so OR-ing their DataArrays
    first makes xarray align them on the union of both coordinate sets. That union is neither
    source axis, and regrid_rectilinear rejects it as non-monotonic -- silently reading the wrong
    cell in older xarray. Masking per source and OR-ing the results on the model grid avoids the
    alignment entirely.
    """
    da = climo(var, month=month)
    return nearest((~np.isfinite(da) | (da >= SENTINEL)).astype(float)) > 0.5


INVALID = (
    unusable(nesdis.clayfrac)
    | unusable(nesdis.sandfrac)
    | unusable(nesdis.uthres)
    | unusable(nesdis.uthres_sg)
    | unusable(baker.feff, month=MONTH)
)

for name, da in (("clay", CLAY), ("sand", SAND), ("uthres", UTHRES), ("feff", FEFF)):
    assert da.dims == ("latitude", "longitude") and da.shape == (NY, NX), (name, da.dims, da.shape)
    assert bool(np.isfinite(da).all()), f"{name}: still carries non-finite values after alignment"
assert INVALID.shape == CLAY.shape and INVALID.dtype == bool, (INVALID.shape, INVALID.dtype)
assert bool(((CLAY + SAND) <= 1.0 + 1e-9).all()), "clay+sand must not exceed 1 where soils are defined"
assert bool((CLAY >= 0).all()) and bool((SAND >= 0).all())
print(f"climatology month index {MONTH} ({first_sample['valid']:%b %Y})")
print(f"invalid share of the {NY}x{NX} grid: {100 * float(INVALID.mean()):5.2f}% (ocean + 999 sentinel)")
print(f"clay {float(CLAY.min()):.3f}-{float(CLAY.max()):.3f}  sand {float(SAND.min()):.3f}-{float(SAND.max()):.3f}  "
      f"uthres {float(UTHRES.min()):.3f}-{float(UTHRES.max()):.3f}  feff {float(FEFF.min()):.3f}-{float(FEFF.max()):.3f}")

# %% [markdown]
# ## 4. From GFS fields to FENGSHA inputs
#
# | CECE input | source | transform |
# |---|---|---|
# | `friction_velocity` | GFS `FRICV` | roll to −180…179; **`u*` used directly**, not recomputed from the 10 m wind |
# | `threshold_velocity` | climatology `uthres` or `uthres_sg` | nearest alignment |
# | `soil_moisture` | GFS `SOILL` level 0 (0–0.1 m) | volume fraction, units are already `Proportion` |
# | `soil_temperature` | GFS `TSOIL` level 0 (0–0.1 m) | K; switches the frozen-soil cap on or off |
# | `pbl_height` | GFS `HPBL` | m; FENGSHA caps it at 3 km internally |
# | `clay_fraction`, `sand_fraction` | climatology `clayfrac`, `sandfrac` | nearest alignment |
# | `silt_fraction` | derived | `clip(1 − clay − sand, 0, 1)` |
# | `erodibility` | constant `1.0` | supply partly encoded in `uthres`/`feff` instead; static SSM unused, see §7 |
# | `drag_partition` | Baker climatology `feff` | nearest alignment, month of the case |
# | `air_density` | derived | `pressure / (287.04 × temperature)` — ideal gas for **dry** air |
# | `snow_fraction` | GFS `SNOD` | binary: `SNOD > 0` |
# | `lake_fraction` | constant `0.0` | no lake field in this path |
# | `land_mask` | GFS `LAND` **and** climatology coverage | `0` where soil data is unusable, else `LAND > 0.5` |
# | `leaf_area_index` | `FENGSHA_GVF_LAI2.nc` monthly LAI | nearest alignment, month of the case; **fed raw** — the sheet sets forest/wetland/urban/snow-ice to LAI = 3.0 and the kernel's f_v = min(VAI/0.6, 1) shuts those cells off |
#
# Units are set here because `field_adapter` compares them exactly (it maps `m/s` to `m s-1`), and every
# value must be finite: CECE rejects NaN outright, so ocean NaN is zeroed and the column is masked out
# instead of left as a hole.

# %%
KDRY = 287.04  # J kg-1 K-1, dry-air gas constant, matching the FENGSHA source
R_EARTH = 6.371e6  # m


def labelled(da, expected_units):
    """Attach the units string `field_adapter` requires, without touching the data."""
    out = da.copy()
    out.attrs["units"] = expected_units
    return out


def to_grid_raw(value):
    """The same longitude roll as `to_grid`, but NaN is preserved (needed for masks)."""
    array = np.asarray(value, dtype=float)
    array = np.concatenate([array[:, ROLL:], array[:, :ROLL]], axis=-1)
    return xr.DataArray(array, dims=("latitude", "longitude"),
                        coords={"latitude": LAT1, "longitude": LON1})


def area_weights():
    """Cell area in m^2 on a regular lat/lon grid: cos(lat) * dlat * dlon * R^2, zero at the poles."""
    dlat = abs(float(np.diff(LAT1).mean())) * np.pi / 180.0
    dlon = abs(float(np.diff(LON1).mean())) * np.pi / 180.0
    w = np.cos(np.deg2rad(LAT1))[:, None] * (dlat * dlon * R_EARTH**2)
    return np.broadcast_to(w, (len(LAT1), len(LON1))).copy()


WEIGHT = area_weights()
# A sign slip in dlat, or cos(deg) instead of cos(rad), shows up here as a wrong total rather than as
# a wrong-looking map, which is exactly why the sum is checked against 4*pi*R^2.
assert float(WEIGHT.min()) >= 0.0
assert abs(float(WEIGHT.sum()) - 4.0 * np.pi * R_EARTH**2) / (4.0 * np.pi * R_EARTH**2) < 0.02, \
    "grid area must integrate to ~4 pi R^2"
print(f"cell area {float(WEIGHT.max()):.4e} m^2 at the equator, global total {float(WEIGHT.sum()):.4e} m^2")


def build_inputs(key, threshold="uthres"):
    """The required FENGSHA inputs plus LAI for one sample, and the mask-justifying numbers."""
    sample = SAMPLES_BY_TIME[key]
    surf, soil, valid = sample["surf"], sample["soil"], sample["valid"]
    pressure, temperature = to_grid(surf.pressure), to_grid(surf.temperature)
    u_star, hpbl, snod = to_grid(surf.FRICV), to_grid(surf.HPBL), to_grid(surf.SNOD)
    moisture = to_grid(soil.SOILL.isel(level=0))
    soil_temperature = to_grid(soil.TSOIL.isel(level=0))
    land_01 = (to_grid_raw(surf.LAND) > 0.5).astype(float)
    mask = land_01.where(~INVALID, 0.0)  # a climatology gap wins over GFS land
    threshold_field = {"uthres": UTHRES, "uthres_sg": UTHRES_SG}[threshold]
    rho = pressure / (KDRY * temperature)

    fields = {
        "friction_velocity": labelled(u_star, "m s-1"),
        "threshold_velocity": labelled(threshold_field, "m s-1"),
        "soil_moisture": labelled(moisture, "1"),
        "soil_temperature": labelled(soil_temperature, "K"),
        "pbl_height": labelled(hpbl, "m"),
        "clay_fraction": labelled(CLAY, "1"),
        "sand_fraction": labelled(SAND, "1"),
        "silt_fraction": labelled((1.0 - CLAY - SAND).clip(0.0, 1.0), "1"),
        "erodibility": labelled(xr.full_like(land_01, 1.0), "1"),
        "drag_partition": labelled(FEFF, "1"),
        "air_density": labelled(rho, "kg m-3"),
        "lake_fraction": labelled(xr.zeros_like(land_01), "1"),
        "snow_fraction": labelled((snod > 0).astype(float), "1"),
        "land_mask": labelled(mask, "1"),
        # Optional import, fed raw: masked classes arrive as LAI = 3.0 and the kernel's
        # VAI/VAIthr clamp turns them into f_bare = 0 (see section 3).
        "leaf_area_index": labelled(LAI, "1"),
    }
    for name, da in fields.items():
        assert da.dims == GRID.dims and da.shape == (NY, NX), (name, da.dims, da.shape)
        assert bool(np.isfinite(da).all()), f"{name}: non-finite value reached the adapter boundary"

    on_land = np.asarray(mask, dtype=float) > 0.5
    gfs_land = np.asarray(to_grid_raw(surf.LAND), dtype=float) > 0.5
    stats = {
        "valid": valid,
        "gfs_land_cols": int(gfs_land.sum()),
        "land_cols": int(on_land.sum()),
        "snow_cols": int((np.asarray(fields["snow_fraction"], dtype=float) > 0)[gfs_land].sum()),
        "frozen_cols": int((soil_temperature.values[gfs_land] <= 273.15).sum()),
        "ustar_p50": float(np.percentile(u_star.values[gfs_land], 50)),
        "ustar_p90": float(np.percentile(u_star.values[gfs_land], 90)),
        "ustar_max": float(u_star.values[gfs_land].max()),
        "rho_min": float(rho.values[gfs_land].min()),
        "rho_max": float(rho.values[gfs_land].max()),
        "uthres_max": float(threshold_field.max()),
    }
    assert set(np.unique(fields["snow_fraction"].values)) <= {0.0, 1.0}
    assert set(np.unique(fields["land_mask"].values)) <= {0.0, 1.0}
    # Bounds catch unit slips (hPa vs Pa is 100x), not weather. Measured over July 2026 at
    # 0.25 deg: rho in [0.577, 1.638] -- the high tail is Antarctic winter (990 hPa at 211 K
    # gives 1.63), the low tail high terrain. The old 1.6 ceiling was a November fit and
    # rejected 24 legitimate July samples.
    assert 0.5 < float(fields["air_density"].min()) < float(fields["air_density"].max()) < 2.0
    assert float(fields["erodibility"].min()) == float(fields["erodibility"].max()) == 1.0
    assert float(fields["lake_fraction"].max()) == 0.0
    assert float(threshold_field.max()) < 2.0, "uthres above 2 m/s means the alignment mixed in a sentinel"
    return fields, stats


def build_report(rows, title):
    """Two-column table of the provenance numbers; §4 calls it for inputs, §5 for emissions."""
    print(f"\n{title}")
    print(f"{'quantity':<26}{'value':>18}")
    for key, value in rows.items():
        # Exponential for the small physically-interesting quantities: a dust flux of 1.68e-06
        # kg m-2 s-1 printed with %.3f is "0.000", which reads as "no emission" instead.
        if isinstance(value, float) and 0.0 < abs(value) < 1e-3:
            text = f"{value:.3e}"
        else:
            text = f"{value:.3f}" if isinstance(value, float) else str(value)
        print(f"{key:<26}{text:>18}")


FIELDS, STATS = build_inputs(FIRST_KEY, CASE["thresholds"][0])
assert set(FIELDS) == {
    "friction_velocity", "threshold_velocity", "soil_moisture", "soil_temperature", "pbl_height",
    "clay_fraction", "sand_fraction", "silt_fraction", "erodibility", "drag_partition",
    "air_density", "lake_fraction", "snow_fraction", "land_mask", "leaf_area_index",
}, sorted(FIELDS)
build_report({
    "sample": f"{FIRST_KEY:%Y-%m-%dT%H:%M}",
    "valid time": f"{STATS['valid']:%Y-%m-%dT%H:%M}",
    "GFS land columns": STATS["gfs_land_cols"],
    "masked by climatology": STATS["gfs_land_cols"] - STATS["land_cols"],
    "columns run": STATS["land_cols"],
    "snow columns (of GFS land)": STATS["snow_cols"],
    "frozen top soil (of GFS land)": STATS["frozen_cols"],
    "u* p50 m/s": STATS["ustar_p50"],
    "u* p90 m/s": STATS["ustar_p90"],
    "u* max m/s": STATS["ustar_max"],
    "air density min kg/m3": STATS["rho_min"],
    "air density max kg/m3": STATS["rho_max"],
    "threshold max m/s": STATS["uthres_max"],
}, title=f"{FIRST_KEY:%Y-%m-%dT%H:%M} input provenance ({CASE['thresholds'][0]})")

# %% [markdown]
# ## 5. FENGSHA runs: two flux formulations x two threshold sets x every sample
#
# Each sample is an independent column load, because the scheme is single-column and every step
# starts from a fresh `Model` (CECE keeps scheme state between steps, so reusing one model would
# carry the previous sample's diagnostics along). The two threshold sets differ only in which
# climatology supplies `threshold_velocity`; the two fluxes differ only in `use_brittle_impaction`,
# which selects the Kok et al. (2014a) brittle-fragmentation flux or the Webb et al. (2020)
# saltation flux (see docs/fengsha.md §Algorithm step 6). Options always come from a loaded
# config, never from a dict built here.
#
# `SAMPLES` is read from the driver window, so widening it to a month is a YAML edit: the loop,
# the maps and the monthly total below all follow without touching this cell.

# %%
import time


FLUXES = ("brittle", "webb")
SAMPLE_KEYS = sorted(SAMPLES_BY_TIME)


def run_case(key, threshold, flux):
    """One Model(["fengsha"]) step on one sample. Returns (emissions, per-bin kg/s, stats)."""
    options = dict(SCHEME_OPTIONS[flux])
    fields, stats = build_inputs(key, threshold)
    with Model(["fengsha"], grid=GRID, options={"fengsha": options}) as model:
        model.set_inputs(fields)
        started = time.perf_counter()
        out = model.step(time=float(SAMPLES_BY_TIME[key]["lead_s"]), dt=DT)
        elapsed = time.perf_counter() - started
    em = out["fengsha_dust_emissions"]
    arr = np.asarray(em, dtype=float)
    assert arr.shape == (NY, NX, len(options["particle_radii"])), arr.shape
    assert bool(np.isfinite(arr).all()) and float(arr.min()) >= 0.0, "emissions must be finite and >= 0"
    weighted = arr * WEIGHT[..., None]  # kg/s per (column, size)
    per_bin = weighted.sum(axis=(0, 1))  # kg/s per size bin
    flux_col = arr.sum(axis=2)  # kg m-2 s-1 per column, all sizes summed
    colsum = weighted.sum(axis=2)  # kg/s per column
    run_stats = dict(stats)
    run_stats.update(
        flux=flux,
        total_kg_s=float(per_bin.sum()),
        emitting_cols=int((colsum > 0).sum()),
        # The peak *flux* (per area) is what the column label claims; the peak load (per column)
        # is the area-weighted sibling. Reporting colsum.max() under a kg m-2 s-1 label gave a
        # four-digit number that no dust emission can be.
        peak_kg_m2_s=float(flux_col.max()),
        peak_kg_s=float(colsum.max()),
        seconds=elapsed,
    )
    index = int(np.argmax(flux_col))
    run_stats["peak_lat"] = float(LAT1[index // len(LON1)])
    run_stats["peak_lon"] = float(LON1[index % len(LON1)])
    return arr, per_bin, run_stats


# %%
RESULTS = {}
for flux in FLUXES:
    for threshold in CASE["thresholds"]:
        for key in SAMPLE_KEYS:
            RESULTS[(flux, threshold, key)] = run_case(key, threshold, flux)

# brittle total divided by Webb total per (threshold, sample): the headline number here. >1 means
# turning brittle impaction on emits more saltation-flux-driven dust than Webb's formulation does.
for threshold in CASE["thresholds"]:
    for key in SAMPLE_KEYS:
        on = RESULTS[("brittle", threshold, key)][2]["total_kg_s"]
        off = RESULTS[("webb", threshold, key)][2]["total_kg_s"]
        assert on >= 0.0 and off >= 0.0, (threshold, key)
        # The forcing and every other option are identical (proved in section 1), so equal totals
        # would mean `use_brittle_impaction` never reached the C++ branch selector and the
        # comparison would be comparing one formulation with itself.
        assert on != off or on == 0.0, (
            f"brittle and Webb gave the same total for {threshold} {key:%Y-%m-%dT%H:%M} "
            "-- use_brittle_impaction did not change the computed flux")
        RESULTS[("brittle", threshold, key)][2]["off_ratio"] = on / off if off > 0 else float("inf")

em0, bins0, st0 = RESULTS[("brittle", CASE["thresholds"][0], FIRST_KEY)]
assert st0["flux"] == "brittle"
assert len(RESULTS) == len(FLUXES) * len(CASE["thresholds"]) * len(SAMPLE_KEYS)
build_report({
    "threshold set": f"{CASE['thresholds'][0]} / {st0['flux']}",
    "valid time": f"{FIRST_KEY:%Y-%m-%dT%H:%M}",
    "total kg/s": st0["total_kg_s"],
    "emitting columns": st0["emitting_cols"],
    "peak flux kg m-2 s-1": st0["peak_kg_m2_s"],
    "peak latitude": st0["peak_lat"],
    "peak longitude": st0["peak_lon"],
    "brittle / Webb total ratio": st0["off_ratio"],
    "bin 1 kg/s": float(bins0[0]),
    "bin 5 kg/s": float(bins0[-1]),
}, title=f"{FIRST_KEY:%Y-%m-%dT%H:%M} emission report ({st0['flux']}, {CASE['thresholds'][0]})")

# The two threshold sets must actually differ -- if they do not, the climatology variable was ignored.
IDENTICAL = all(
    np.array_equal(RESULTS[("brittle", CASE["thresholds"][0], key)][0],
                   RESULTS[("brittle", CASE["thresholds"][1], key)][0])
    for key in SAMPLE_KEYS
)
assert not IDENTICAL, "uthres and uthres_sg gave identical emissions"

# Per-sample totals, aggregated to the window budget. `dt` converts the kg/s flux to the mass each
# sample represents, so the sum below is a window mass, not an average of rates.
#
# 1 Tg = 1e9 kg (a teragram is 1e12 g). Dividing kg by 1e12 gives Pg, which mislabels the column by
# 1000x -- the kind of slip that turns a plausible 9,800 Tg/yr into an implausible 9.8 and invites a
# hunt for a bug in the scheme instead of in this line.
SAMPLES_PER_DAY = int(round(86400 / DT))
WINDOW_DAYS = len(SAMPLE_KEYS) / SAMPLES_PER_DAY
KG_PER_TG = 1.0e9
assert KG_PER_TG == 1.0e9, "a teragram is 1e9 kg; 1e12 would silently be a petagram"
WINDOW_TG = {}
for flux in FLUXES:
    for threshold in CASE["thresholds"]:
        total = sum(RESULTS[(flux, threshold, key)][2]["total_kg_s"] for key in SAMPLE_KEYS) * DT
        WINDOW_TG[(flux, threshold)] = total / KG_PER_TG

print(f"\n{'flux':<9}{'set':<10}{'window Tg':>12}{'mean kg/s':>13}"
      f"{'peak reproj Tg/yr':>19}")
for (flux, threshold), tg in WINDOW_TG.items():
    mean = sum(RESULTS[(flux, threshold, k)][2]["total_kg_s"] for k in SAMPLE_KEYS) / len(SAMPLE_KEYS)
    # Scaling a window to a year is only honest as a rate extrapolation; label it as such.
    annual = tg * 365.0 / max(WINDOW_DAYS, 1e-9)
    print(f"{flux:<9}{threshold:<10}{tg:>12.2f}{mean:>13.3e}{annual:>19.0f}")
print(f"window {WINDOW_DAYS:.2f} days ({len(SAMPLE_KEYS)} samples at {DT / 3600:.0f}-hourly); "
      f"1 Tg = {KG_PER_TG:.0e} kg")
print("for scale: published global dust emission budgets are 1000-3000 Tg/yr. This path passes "
      "erodibility = 1, but supply limitation is partly baked into uthres (bare-surface-aware "
      "threshold) and the hybrid feff drag partition -- see section 7 before reading a total "
      "above that range as missing erodibility alone")

# %% [markdown]
# ## 5b. Calibrated levers (2500 Tg/yr annual fit)
#
# The two YAML files deliberately keep the **reference constants** (`alpha = 1.0`,
# `c_tune = 0.05`): their identical-forcing contract is what makes the ON/OFF comparison
# above meaningful. The calibrated values below were fitted separately, on the same
# inputs this notebook uses (LAI fed raw, per-source coverage masks), over **four
# representative months of 2026 (Jan/Apr/Jul/Oct)** and verified end-to-end at
# 2500.0 Tg/yr with 0.00 % error (`cache/calibrated_2500*.json` on the analysis machine).
#
# Both levers are *exact linear prefactors* in the kernel -- Webb's `alpha` and the
# brittle branch's `c_tune` (verified to 1e-16 relative error) -- so
# `tuned_total = reference_total * value / reference` needs no re-run to predict, and
# the table below applies them to this window's own results. The annual fit is against
# the four-month annualisation, **not** this single window: July runs ~1.2x the annual
# mean rate, so the July-reprojected column here reads above 2500 by design.
#
# | branch | threshold set | lever | reference | calibrated (2500 Tg/yr) |
# |---|---|---|---|---|
# | brittle | `uthres` | `c_tune` | 0.05 | **0.014864** |
# | brittle | `uthres_sg` | `c_tune` | 0.05 | **0.026720** |
# | webb | `uthres` | `alpha` | 1.0 | **0.673944** |
# | webb | `uthres_sg` | `alpha` | 1.0 | **1.045416** |
#
# At equal annual totals the branches still differ in *seasonality*: the brittle runs
# are ~15-22 % colder in January and hotter in July (its `u*^(2+kappa)` wind sensitivity
# concentrates emission into strong-wind events). Same budget, different temporal
# distribution -- relevant if this feeds a transport model.

# %%
# (lever name, reference value, calibrated value for a 2500 Tg/yr four-month annual fit)
CALIBRATED = {
    ("brittle", "uthres"): ("c_tune", 0.05, 0.014864),
    ("brittle", "uthres_sg"): ("c_tune", 0.05, 0.026720),
    ("webb", "uthres"): ("alpha", 1.0, 0.673944),
    ("webb", "uthres_sg"): ("alpha", 1.0, 1.045416),
}

print(f"\n{'flux':<9}{'set':<10}{'lever':<8}{'value':>10}{'window Tg':>12}"
      f"{'reproj Tg/yr':>14}")
for (flux, threshold), tg in WINDOW_TG.items():
    lever, ref, value = CALIBRATED[(flux, threshold)]
    tuned_tg = tg * value / ref  # exact: the lever is a linear prefactor on every cell
    annual = tuned_tg * 365.0 / max(WINDOW_DAYS, 1e-9)
    print(f"{flux:<9}{threshold:<10}{lever:<8}{value:>10.6f}{tuned_tg:>12.2f}{annual:>14.0f}")
print("reproj is this window's rate x 365 (July runs hot); the levers were fitted so the")
print("Jan/Apr/Jul/Oct annualisation -- not July alone -- lands on 2500 Tg/yr.")

# %% [markdown]
# ## 6. Maps and totals
#
# Geography first, then the numbers behind it: this path is still a data-pipeline demonstration, and
# the Sahel column that lights up in the emissions panel is the same one the climatology flags as the
# most erodible in the world.
#
# The comparison figure is the point of the notebook: brittle impaction ON against Webb OFF on the
# **same** global colour scale, as a **window mean**, with `log10(ON/OFF)` so the sign of the
# difference is visible where the two formulations both emit. Both threshold sets are columns, because
# a shared scale is only meaningful inside one forcing set.
#
# Overlays use Cartopy's Natural Earth shapefiles (cached under $XDG_DATA_HOME/cartopy on the
# `/cache` volume after the first run). Coastlines and political borders are drawn with the
# 50 m dataset: crisp enough at this scale and ~1 MB, so no ~60 MB 10 m download.

# %%
import cartopy.crs as ccrs
import cartopy.feature as cfeature
import matplotlib.pyplot as plt

# The launcher runs the kernel with MPLBACKEND=Agg so a headless `python file.py` works, but Agg
# alone never *displays* a figure: nbconvert captures nothing. Switch to inline when there is a
# shell, and stay on Agg when the file is executed as a plain script.
try:
    get_ipython().run_line_magic("matplotlib", "inline")  # noqa: F821
    _INLINE = True
except NameError:
    _INLINE = False

FIGSIZE = (11, 8)
WEST, EAST, SOUTH, NORTH = -25.0, 15.0, 10.0, 32.0  # the Sahel band FENGSHA cares about in November
PC = ccrs.PlateCarree()  # the model grid is already lon/lat, so the plot CRS = the data CRS


def extent():
    """Pixel edges for imshow: half a cell beyond the outermost nodes, whatever the resolution."""
    dx = abs(float(np.diff(LON1).mean())) / 2.0
    dy = abs(float(np.diff(LAT1).mean())) / 2.0
    return [float(LON1[0]) - dx, float(LON1[-1]) + dx, float(LAT1[-1]) - dy, float(LAT1[0]) + dy]


def geo_overlays(ax, *, borders=False, labels=False):
    """Natural Earth coastlines (+ optionally country borders) over a PlateCarree panel.

    Coast white with a dark underlay so they read on any cmap, from Greys land-mask (light) to
    magma (dark). Called on each panel once; shapefiles are lazily loaded from the volume cache.
    """
    ax.coastlines(resolution="50m", linewidth=0.9, color="0.1", zorder=3)
    ax.coastlines(resolution="50m", linewidth=0.4, color="white", zorder=4)
    if borders:
        ax.add_feature(cfeature.BORDERS.with_scale("50m"), linewidth=0.4,
                       edgecolor="0.3", facecolor="none", zorder=3)
    gl = ax.gridlines(crs=PC, linewidth=0.3, color="0.5", alpha=0.35, linestyle=(0, (2, 3)),
                      draw_labels=labels, x_inline=False, y_inline=False, zorder=2)
    if labels:
        gl.top_labels = False
        gl.right_labels = False
        # leave gl.xformatter / gl.yformatter alone so cartopy's default degrees Formatter stays.
        # Assigning None here looks harmless but crashes draw(): geoaxes calls formatter.set_locs().


fig, axes = plt.subplots(2, 2, figsize=FIGSIZE, subplot_kw={"projection": PC})
panels = (
    ("threshold velocity m/s", np.asarray(UTHRES), "magma", None),
    ("friction velocity m/s", np.asarray(FIELDS["friction_velocity"]), "turbo", 0.0),
    ("snow fraction", np.asarray(FIELDS["snow_fraction"]), "Blues", None),
    ("land mask used", np.asarray(FIELDS["land_mask"]), "Greys", None),
)
for ax, (title, array, cmap, clip) in zip(axes.ravel(), panels):
    shown = np.ma.masked_where(array <= clip, array) if clip is not None else array
    # `origin="upper"` still matters here: LAT1 descends from +90, so row 0 of `shown` must be
    # drawn at the top or the whole panel mirrors north-south. Cartopy only fixes the projection;
    # pixel row order is still imshow's, and the extent() pair is (lon-, lat+) top-left in LAT1[0].
    ax.imshow(shown, origin="upper", extent=extent(), transform=PC, cmap=cmap, aspect="auto")
    ax.set_global()
    geo_overlays(ax, labels=True)
    ax.set_title(title, pad=1)
fig.tight_layout()
if _INLINE:  # a bare `fig` expression would ALSO emit an execute_result next to the image
    plt.show()

# %%
# The comparison figure. Two rows of global dust flux share ONE LogNorm, and the third row is
# log10(ON/OFF) on ONE symmetric diverging scale, so a panel's colour means the same absolute
# flux (or the same ratio) everywhere in the figure. §6b after it crops the same comparison region by
# region onto its own in-region colour scale (still rows of ON, OFF and log10), because a shared
# global scale hides whether brittle vs Webb differ inside a single basin.
import matplotlib
import matplotlib.colors as mcolors

# masked ratio cells go fully transparent (cartopy rejects an opaque `bad` on pcolormesh), so
# the figure's own face colour reads as "no emission in at least one branch".

LON_MESH, LAT_MESH = np.meshgrid(LON1, LAT1)


def flux_panel(ax, array, norm, cmap):
    """One global dust panel on a shared scale, with the geography overlays."""
    mesh = ax.pcolormesh(
        LON_MESH, LAT_MESH, np.ma.masked_where(array <= 0, array),
        norm=norm, cmap=cmap, shading="nearest", transform=PC, zorder=1,
    )
    ax.set_global()  # the comparison is global: an autoscaled crop would hide where else it emits
    geo_overlays(ax, borders=True, labels=False)
    return mesh


GLOBAL_FIGS = {}
# Time means, not a panel per sample: a month of 3-hourly samples is 248 panels, and the question
# the figure answers is where the two formulations differ *in this window*, which is a mean.
MEAN_FLUX = {}
for _flux in FLUXES:
    for _threshold in CASE["thresholds"]:
        _stack = np.stack([RESULTS[(_flux, _threshold, k)][0].sum(axis=-1) for k in SAMPLE_KEYS])
        MEAN_FLUX[(_flux, _threshold)] = _stack.mean(axis=0)

_finite_positive = np.concatenate([
    m[m > 0].ravel() for m in MEAN_FLUX.values()
])
assert _finite_positive.size, "neither flux produced an emitting column in the whole window"
# One shared LogNorm for every flux panel: independently autoscaled log panels make the Webb flux
# look as strong as the brittle flux, which is the easiest way to lie with this figure.
# Floor the decade span at eight: below ~1e-8 of the brightest cell the magma ramp cannot show
# anything, and the raw minimum is a sub-normal 1e-154, not a physical dimming.
_vmax = float(_finite_positive.max())
_vmin = max(float(_finite_positive.min()), _vmax * 1e-8)
assert _vmin > 0 and _vmin <= _vmax
shared = mcolors.LogNorm(vmin=_vmin, vmax=_vmax)

fig, axes = plt.subplots(3, len(CASE["thresholds"]), figsize=(13, 8.5),
                         subplot_kw={"projection": PC}, squeeze=False)
drawn, peaks = [], []
for col, threshold in enumerate(CASE["thresholds"]):
    on = MEAN_FLUX[("brittle", threshold)]
    off = MEAN_FLUX[("webb", threshold)]
    drawn.append(flux_panel(axes[0][col], on, shared, "magma"))
    axes[0][col].set_title(f"brittle ON  {threshold}", pad=1)
    drawn.append(flux_panel(axes[1][col], off, shared, "magma"))
    axes[1][col].set_title(f"Webb OFF  {threshold}", pad=1)
    with np.errstate(divide="ignore", invalid="ignore"):
        log_ratio = np.where((on > 0) & (off > 0), np.log10(on / off), np.nan)
    finite = log_ratio[np.isfinite(log_ratio)]
    peak = float(np.abs(finite).max()) if finite.size else 0.0
    peaks.append(peak)
    cmap = matplotlib.colormaps["RdBu_r"].copy()
    # alpha=0, not a grey: cartopy warns and ignores an opaque bad colour on pcolormesh
    cmap.set_bad(alpha=0.0)
    axes[2][col].pcolormesh(
        LON_MESH, LAT_MESH, np.ma.masked_invalid(log_ratio),
        norm=mcolors.TwoSlopeNorm(vmin=-max(peak, 1e-3), vcenter=0.0, vmax=max(peak, 1e-3)),
        cmap=cmap, shading="nearest", transform=PC, zorder=1,
    )
    axes[2][col].set_global()
    geo_overlays(axes[2][col], borders=True)
    axes[2][col].set_title(f"log10 ON/OFF  {threshold}  ±{peak:.1f}", pad=1)
assert all(a.norm is shared for a in drawn), "a flux panel left the shared scale"
for row, label in enumerate(("brittle impaction ON", "Webb saltation OFF", "log10(ON / OFF)")):
    axes[row][0].text(-0.08, 0.5, label, transform=axes[row][0].transAxes,
                      rotation=90, va="center", ha="right", fontsize=9)
fig.suptitle(f"FENGSHA dust emission, window mean: brittle impaction vs Webb "
             f"({_start:%Y-%m-%d} .. {_end:%Y-%m-%d}, {len(SAMPLE_KEYS)} samples, shared colour scale)")
fig.tight_layout()
fig.colorbar(drawn[0], ax=list(axes[0]) + list(axes[1]), fraction=0.03, pad=0.02,
             label="kg m-2 s-1 (time mean)")
GLOBAL_FIGS["window"] = fig
print(f"shared flux scale {shared.vmin:.2e}..{shared.vmax:.2e} kg m-2 s-1 "
      f"(raw minimum {float(_finite_positive.min()):.1e}, floored to 8 decades); "
      f"log10(ON/OFF) peak " + ", ".join(
          f"{t} ±{p:.2f} (x{10 ** p:.1f})" for t, p in zip(CASE["thresholds"], peaks)))
if _INLINE:
    plt.show()

# %% [markdown]
# ### 6b. Regional zooms: brittle-ON vs Webb-OFF, basin by basin
#
# The global figure above compares the two fluxes on one world colour scale, which buries the
# question the comparison actually asks: *inside a source basin*, where does brittle impaction turn
# emission on that Webb saltation does not? Below is one figure per (region, threshold set), with
# **three rows** — `brittle ON`, `Webb OFF`, and `log10(ON/OFF)` — and the four forecast leads as
# columns. A region therefore gets a `uthres` figure and a `uthres_sg` figure.
#
# Colour scale: **in-region, per figure.** The two flux rows share one `LogNorm` spanning the
# brightest emitting cell *in that basin* (floored at six decades below the peak, same rule as §6),
# so ON-vs-OFF is directly comparable inside the figure. Panel titles still print the in-region peak;
# a near-empty basin is labelled at its actual, tiny magnitude rather than hidden by a shared scale.
# The ratio row uses one symmetric `TwoSlopeNorm` per figure.
#
# Regions (**Sahel**, **CONUS**, **Gobi / Taklamakan**, **Sahara→Atlantic dust belt**): the Sahel is
# the source this path already flags; the other three are what a reader asked to see in the same
# November window — whether the US High Plains, the East-Asian basins, or the transported Saharan
# plume over the ocean show an ON/OFF contrast at all.

# %%
# (label, west, east, south, north) in degrees. WEST/EAST/SOUTH/NORTH is the Sahel box used above.
REGIONS = [
    ("Sahel", WEST, EAST, SOUTH, NORTH),
    ("CONUS", -125.0, -66.0, 24.0, 50.0),
    ("Gobi / Taklamakan", 73.0, 118.0, 32.0, 48.0),
    ("Dust belt (Sahara -> Atlantic)", -80.0, 50.0, 8.0, 28.0),
]
DECADE_FLOOR = 1e-6  # same decade cap as §6, applied strictly inside each basin and threshold

REGION_FIGS: dict[str, object] = {}
for label, west, east, south, north in REGIONS:
    crop = (LON_MESH >= west) & (LON_MESH <= east) & (LAT_MESH >= south) & (LAT_MESH <= north)
    assert crop.any(), f"{label}: the box selected no grid cells"
    # rows: brittle window mean, Webb window mean, log10 ratio; columns: the two threshold sets
    fig, axes = plt.subplots(3, len(CASE["thresholds"]), figsize=(11, 8.5),
                             subplot_kw={"projection": PC}, squeeze=False)
    region_positive = np.concatenate([
        MEAN_FLUX[(f, t)][crop] for f in FLUXES for t in CASE["thresholds"]
    ])
    region_positive = region_positive[region_positive > 0]
    assert region_positive.size, f"{label}: neither flux emits inside the basin"
    vmax = float(region_positive.max())
    vmin = max(float(region_positive.min()), vmax * DECADE_FLOOR)
    assert 0 < vmin <= vmax
    region_shared = mcolors.LogNorm(vmin=vmin, vmax=vmax)
    drawn, ratio_meshes, ratio_peaks = [], [], []
    for col, threshold in enumerate(CASE["thresholds"]):
        panels = {"brittle": MEAN_FLUX[("brittle", threshold)],
                  "webb": MEAN_FLUX[("webb", threshold)]}
        for rox, flux in zip((axes[0][col], axes[1][col]), FLUXES):
            array = panels[flux]
            mesh = rox.pcolormesh(
                LON_MESH, LAT_MESH, np.ma.masked_where((array <= 0) | ~crop, array),
                norm=region_shared, cmap="magma", shading="nearest", transform=PC, zorder=1)
            rox.set_extent([west, east, south, north], crs=PC)
            geo_overlays(rox, borders=True, labels=False)
            rox.set_title(f"{'brittle' if flux == 'brittle' else 'Webb'} {threshold}  "
                          f"{float(array[crop].max()):.1e}", pad=1)
            drawn.append(mesh)
        on_region, off_region = panels["brittle"], panels["webb"]
        with np.errstate(divide="ignore", invalid="ignore"):
            lr = np.where((on_region > 0) & (off_region > 0), np.log10(on_region / off_region), np.nan)
        lr = np.ma.masked_invalid(np.where(crop, lr, np.nan))
        finite = lr.compressed()
        pmax = float(np.abs(finite).max()) if finite.size else 0.0
        ratio_peaks.append(pmax)
        cmap = matplotlib.colormaps["RdBu_r"].copy()
        cmap.set_bad(alpha=0.0)
        axr = axes[2][col]
        ratio_meshes.append(axr.pcolormesh(
            LON_MESH, LAT_MESH, lr,
            norm=mcolors.TwoSlopeNorm(vmin=-max(pmax, 1e-3), vcenter=0.0, vmax=max(pmax, 1e-3)),
            cmap=cmap, shading="nearest", transform=PC, zorder=1))
        axr.set_extent([west, east, south, north], crs=PC)
        geo_overlays(axr, borders=True, labels=False)
        # Hoisted out of the f-string: Python < 3.12 rejects a backslash inside a format
        # expression, and this cell is otherwise 3.11-compatible.
        ratio_label = f"\u00b1{pmax:.1f}" if finite.size else "no overlap"
        axr.set_title(f"log10 ON/OFF  {threshold}  {ratio_label}", pad=1)
    assert all(a.norm is region_shared for a in drawn), "a flux panel left its in-region scale"
    for row, legend in ((0, "brittle"), (1, "Webb"), (2, "log10")):
        axes[row][0].set_ylabel(legend, fontsize=8, rotation=0, labelpad=28, va="center", ha="right")
    fig.suptitle(f"{label}: brittle ON (top) vs Webb OFF (middle) vs log10(ON/OFF) (bottom), "
                 f"window mean {_start:%Y-%m-%d} .. {_end:%Y-%m-%d}, "
                 f"{west:.0f}..{east:.0f}E {south:.0f}..{north:.0f}N")
    fig.tight_layout()
    cbar = fig.colorbar(drawn[0], ax=list(axes[0]) + list(axes[1]), fraction=0.03, pad=0.02)
    cbar.set_label(u"kg m\u207b\u00b2 s\u207b\u00b9 (in-region scale, shared by both flux rows)")
    fig.colorbar(ratio_meshes[int(np.argmax(ratio_peaks))], ax=list(axes[2]), fraction=0.04,
                 pad=0.02, label="log10 ON/OFF (per threshold scale)")
    overlap = any(p > 0.0 for p in ratio_peaks)
    print(f"{label}: in-region shared flux scale {region_shared.vmin:.2e}..{region_shared.vmax:.2e}; "
          + ", ".join(f"{t} ratio " + (f"\u00b1{max(ratio_peaks):.1f} decades" if overlap
                                         else "no overlap") for t in CASE["thresholds"]))
    REGION_FIGS[label] = fig
    if _INLINE:
        plt.show()


# %%
# Numbers behind the pictures: a latitude profile, the source bands it actually produced, and the
# per-sample totals for both formulations side by side.
ZONAL = {}
for flux in FLUXES:
    for threshold in CASE["thresholds"]:
        # kg/s per latitude band, summed over the window (so the profile is a budget, not a rate)
        ZONAL[(flux, threshold)] = (MEAN_FLUX[(flux, threshold)] * WEIGHT).sum(axis=1) * len(SAMPLE_KEYS)

_share = ZONAL[("brittle", CASE["thresholds"][0])]
assert np.isfinite(_share).all() and float(_share.sum()) > 0.0


def source_bands(zonal, lat, min_share=0.02, max_bands=8):
    """Contiguous latitude bands holding >= min_share of the run's total, derived from the data.

    Region names are earned, not assumed: the band list comes from this run's own flux, so the
    notebook cannot end up claiming a source region the forcing does not produce.
    """
    share = np.asarray(zonal, dtype=float) / max(float(np.asarray(zonal).sum()), 1e-30)
    picked = sorted(i for i in range(len(share)) if share[i] >= min_share)[:max_bands]
    bands, current = [], []
    for i in picked:
        if current and i != current[-1] + 1:
            bands.append(current)
            current = []
        current.append(i)
    if current:
        bands.append(current)
    # LAT1 descends from +90, so report each band low-latitude-first regardless of index order.
    return [
        (min(float(lat[b[0]]), float(lat[b[-1]])), max(float(lat[b[0]]), float(lat[b[-1]])),
         float(share[b].sum()))
        for b in bands if b
    ]


SOURCE_BANDS = source_bands(_share, LAT1)
assert SOURCE_BANDS, "no latitude band reached 2% of the total, so the profile is not a source map"
build_report(
    {f"band {lo:+.0f}..{hi:+.0f} deg": share for lo, hi, share in SOURCE_BANDS},
    title=f"brittle-ON latitude bands >= 2% of the {len(SAMPLE_KEYS)}-sample window total",
)

# Time series: the per-sample global load, which is the series a tuning sweep actually looks at.
fig3, axes3 = plt.subplots(1, 2, figsize=(12.5, 4.4), sharey=True)
for ax, threshold in zip(axes3, CASE["thresholds"]):
    x = np.arange(len(SAMPLE_KEYS))
    on = np.array([RESULTS[("brittle", threshold, k)][2]["total_kg_s"] for k in SAMPLE_KEYS])
    off = np.array([RESULTS[("webb", threshold, k)][2]["total_kg_s"] for k in SAMPLE_KEYS])
    ax.plot(x, on, "-", lw=0.9, label="brittle impaction ON")
    ax.plot(x, off, "-", lw=0.9, label="Webb saltation OFF")
    ax.set_yscale("log")
    ax.set_title(threshold)
    ax.set_xlabel(f"sample index ({len(SAMPLE_KEYS)} at {DT / 3600:.0f}-hourly)")
    ax.set_ylabel("global dust load kg/s")
    ax.legend(fontsize=8)
fig3.suptitle(f"Area-weighted global dust load per sample, {_start:%Y-%m-%d} .. {_end:%Y-%m-%d}")
fig3.tight_layout()
if _INLINE:
    plt.show()

fig4, axes4 = plt.subplots(1, 2, figsize=(12.5, 4.4), sharey=True)
for ax, threshold in zip(axes4, CASE["thresholds"]):
    lat = np.asarray(LAT1, dtype=float)
    ax.plot(ZONAL[("brittle", threshold)], lat, "-", label="brittle impaction ON")
    ax.plot(ZONAL[("webb", threshold)], lat, "--", label="Webb saltation OFF")
    ax.set_xscale("log")  # the LOAD is the log axis; latitude stays linear and north-up
    ax.set_ylim(-90.5, 90.5)
    ax.invert_yaxis()  # LAT1 descends from +90; the plot must read north-up
    ax.set_xlabel("dust load kg/s per latitude band (window summed)")
    ax.set_ylabel("latitude")
    ax.set_title(f"{threshold}: zonal contribution")
    ax.axhline(0, color="0.6", lw=0.6)
    ax.legend(fontsize=8)
fig4.suptitle("Where the dust comes from: latitude bands, derived from this run (not assumed)")
fig4.tight_layout()
if _INLINE:
    plt.show()

# %% [markdown]
# ## 7. Known limitations of this path
#
# - **`erodibility = 1`, but supply is not unrestricted.** The SSM field passed to the scheme is
#   constant 1, yet supply limitation is partly *baked into the other inputs*: the NESDIS `uthres`
#   already accounts for the bare-surface fraction (a poorly erodible surface carries a higher
#   effective threshold, which suppresses emission before SSM ever multiplies), and the Baker
#   `feff` is the hybrid drag partition (albedo-derived bare-soil shadowing × vegetation
#   sheltering, per the sheet's own history attribute). What is genuinely absent is the *static*
#   sediment-supply map — the sheet ships one (`albedo_drag`, "Sediment Supply Map") but this
#   path does not use it; the Webb branch would consume it through `SSM^gamma`, while the brittle
#   branch replaces it with the transient erodibility `C_d` by design (docs/fengsha.md). So the
#   absolute total is not the naive "fully erodible everywhere" upper bound, and a global tuning
#   multiplier fitted here should not be read as recovering a wholly missing erodibility map —
#   it also risks double-counting sheltering that `uthres` and `feff` already encode.
# - **Frozen soil is a cliff, not a threshold.** No land column with a top soil layer at or below
#   273.15 K emits at all, and the GFS soil level cannot resolve the diurnal skin/soil split that a
#   desert column actually has, so this suppression is stronger than the literature's liquid-fraction
#   weighting. Read the count in the §4 provenance table for the configured grid.
# - **`lake_fraction = 0`.** Great Salt Lake / Caspian-type sources are not masked out.
# - **Vegetation now enters twice, by design of the inputs.** LAI drives f_bare's (1 - f_v)
#   factor with the sheet's own mask (forest/wetland/urban/snow-ice at LAI = 3.0), while the
#   hybrid `feff` already contains a vegetation-sheltering component. Whether the two
#   double-count sheltering is a question for the input developer, not something this path
#   resolves; the totals below carry both.
# - **Nearest, not conservative.** A model cell is described by one 0.1° climatology cell; the
#   desert edges therefore step instead of blending. `land_mask` is zeroed wherever the 10 km
#   (0.1°) sheet has no soil data, so a fifth to a half of the GFS land columns never run, depending
#   on resolution — the §4 provenance table reports the actual split.
# - **`u*` comes from GFS `FRICV`.** It is not recomputed from the 10 m wind, so this notebook cannot
#   exercise the scheme's internal friction-velocity inversion.
# - **The atmosphere is ideal gas and `pressure`/`temperature` are the GFS surface fields.** No moisture
#   correction, so `air_density` is a few tenths of a percent low over humid oceans — those columns are masked.
# - **`time` is the sample's lead in seconds, not the clock.** FENGSHA ignores it, and every sample
#   gets a fresh `Model`, so `Model.step`'s contiguity check can never span two samples.
# - **A window total is not an annual budget.** A month of one year carries that month's
#   meteorology; annualising it by rate extrapolation (the §5 table labels this) is a scaling
#   convenience, not a climatology.
# - **The on/off comparison cannot speak about size distribution.** Both branches run the same bin
#   geometry from the two config files, so the Kok et al. (2014b) weights `D(n)` are identical
#   by construction**: the difference appears only in the total flux and in which columns emit. Reading
#   the panels as "brittle fragmentation changes the grain size" would be wrong.
# - **Webb-branch absolute values are not comparable with observations, only with the ON branch.** The
#   OFF flux carries the Marticorena & Bergametti `k_v/h` ratio (capped at `kvhmax`, ~1e-4 m at these
#   clay fractions) times `SSM^gamma`, while the ON flux uses the transient erodibility `C_d` and
#   `c_tune`. The two encode soil supply differently, which is why the ratio is the number to look at,
#   not either total on its own.
# - **`driver:` is duplicated across the two config files.** Their blocks must be identical; the §1
#   equality assert plus `gfs_docker_checks.py configs` is what stops them drifting apart.
