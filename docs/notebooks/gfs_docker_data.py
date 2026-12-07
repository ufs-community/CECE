# %% [markdown]
# GFS archive access for the FENGSHA GFS notebook, shared by `gfs-docker.sh` (which warms the
# default case) and the notebook (which fetches whatever the user edits CASE to). Remote
# *decoding* is not usable: grib2io's xarray backend hands the `s3://` URI to builtin `open()`,
# so the file has to exist locally before MONETIO can read it.

# %%
from __future__ import annotations

import argparse
import ssl
import urllib.request
from pathlib import Path

BUCKET = "noaa-gfs-bdp-pds"

# GFS is published four times a day (00/06/12/18 UTC); the off hours 03/09/15/21 return 404, so
# 3-hourly sampling comes from a lead, not a cycle -- 00z f003 *is* 03 UTC.
DEFAULT_PRODUCT = "pgrb2.1p00"
# name -> (ny, nx).  Used to reject a decoded cube of the wrong resolution before it reaches CECE.
PRODUCTS = {
    "pgrb2.1p00": (181, 360),
    "pgrb2.0p50": (361, 720),
    "pgrb2.0p25": (721, 1440),
}
# Approximate on-disk size per lead, for the cache-sizing printout.
PRODUCT_MB = {"pgrb2.1p00": 42, "pgrb2.0p50": 130, "pgrb2.0p25": 510}

# Post-2025 GFS archive layout: one flat directory per cycle hour.
TEMPLATE = "gfs.{date}/{hour:02d}/atmos/gfs.t{hour:02d}z.{product}.f{lead:03d}"

MIN_BYTES = 8 * 1024 * 1024  # a truncated download is worse than no download at all


def object_key(date: str, hour: int, lead: int, product: str = DEFAULT_PRODUCT) -> str:
    if product not in PRODUCTS:
        raise ValueError(f"unknown GFS product {product!r}; known: {sorted(PRODUCTS)}")
    return TEMPLATE.format(date=date, hour=hour, lead=lead, product=product)


def url_for(date: str, hour: int, lead: int, product: str = DEFAULT_PRODUCT) -> str:
    return f"https://{BUCKET}.s3.amazonaws.com/" + object_key(date, hour, lead, product)


def grib_path(cache_dir: str, date: str, hour: int, lead: int,
              product: str = DEFAULT_PRODUCT) -> Path:
    """Cache filename with the key's slashes folded out, so the cycle stays in the name."""
    return Path(cache_dir) / object_key(date, hour, lead, product).replace("/", "_")


def _urlopen(url: str, no_ssl_verify: bool):
    if no_ssl_verify:
        ctx = ssl.create_default_context()
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        return urllib.request.urlopen(url, timeout=1800, context=ctx)
    return urllib.request.urlopen(url, timeout=1800)


def _fetch(url: str, tmp: Path, no_ssl_verify: bool) -> None:
    """Stream url into tmp; the single network touchpoint (stubbed by the host checks)."""
    with _urlopen(url, no_ssl_verify) as resp, open(tmp, "wb") as fh:
        while True:
            chunk = resp.read(1 << 20)
            if not chunk:
                break
            fh.write(chunk)


def ensure_gribs(cache_dir: str, date: str, hour: int, leads, no_ssl_verify: bool = False,
                 product: str = DEFAULT_PRODUCT, quiet: bool = False):
    """Return a local path per lead, fetching only what is missing.

    ``product`` selects the archive resolution (see ``PRODUCTS``).  ``quiet=True`` suppresses the
    per-file log lines; month-long sweeps stage hundreds of half-gigabyte files and print their
    own progress instead.
    """
    cache = Path(cache_dir)
    cache.mkdir(parents=True, exist_ok=True)
    out = []
    for lead in leads:
        dest = grib_path(cache_dir, date, hour, lead, product)
        if dest.is_file() and dest.stat().st_size >= MIN_BYTES:
            if not quiet:
                print(f"cached  {dest.name}  {dest.stat().st_size / 1e6:6.1f} MB", flush=True)
        else:
            url = url_for(date, hour, lead, product)
            tmp = dest.with_suffix(dest.suffix + ".part")
            if not quiet:
                print(f"fetch   {url}", flush=True)
            _fetch(url, tmp, no_ssl_verify)
            size = tmp.stat().st_size if tmp.exists() else 0
            if size < MIN_BYTES:
                tmp.unlink(missing_ok=True)
                raise RuntimeError(f"{url}: got {size} bytes")
            tmp.replace(dest)
            if not quiet:
                print(f"    ->  {dest.name}  {dest.stat().st_size / 1e6:6.1f} MB", flush=True)
        dest.chmod(0o666)
        out.append(dest)
    return out


def parse_leads(text: str) -> list[int]:
    return [int(x) for x in text.split(",") if x.strip()]


# ---------------------------------------------------------------------------------------------
# Icechunk cache
#
# Decoding a 0.25-degree GRIB costs ~20 s per half-gigabyte file, and a month of 3-hourly
# samples is 248 of them, so every re-run pays the same price for the same numbers.  Icechunk
# stores the *decoded* cubes instead: the 506 MB GRIB above becomes a 30 MB store, and a repeat
# read is a chunk open rather than a GRIB scan.  One store per (product, cycle, lead), holding
# the MONETIO groups as sub-groups, so a store is self-describing and can be deleted on its own.
# ---------------------------------------------------------------------------------------------

ICECHUNK_SUFFIX = ".icechunk"


def icechunk_path(cache_dir: str, date: str, hour: int, lead: int,
                  product: str = DEFAULT_PRODUCT, icechunk_dir: str | None = None) -> Path:
    """Where the decoded cache for one cycle/lead lives."""
    root = Path(icechunk_dir) if icechunk_dir else Path(cache_dir) / "icechunk"
    return root / product / date / f"{hour:02d}" / f"f{lead:03d}{ICECHUNK_SUFFIX}"


def _open_icechunk(store_path: Path, groups):
    """Read a store and return *materialised* datasets with no live session behind them.

    Every ``Repository.open`` keeps an Icechunk session alive with its own Tokio thread
    pool. Returning lazy xarray datasets would pin one session per sample -- a month of
    248 stores held ~470+ threads. ``load()`` plus ``close()`` drops the store references,
    so CPython refcounting reclaims the session and its threads before the next store
    opens. No ``gc.collect()`` here on purpose: with a month of cubes retained, a full
    collection per open takes seconds and starves the ipykernel heartbeat, which kills
    the kernel (measured: DeadKernelError right after §2 finishes loading).
    """
    import icechunk
    import xarray as xr

    repo = icechunk.Repository.open(icechunk.local_filesystem_storage(str(store_path)))
    session = repo.readonly_session("main")
    cubes = {}
    for name in groups:
        ds = xr.open_zarr(session.store, group=name, consolidated=False, zarr_format=3)
        cubes[name] = ds.load()
        ds.close()
    del session, repo
    return cubes


def _write_icechunk(store_path: Path, cubes: dict) -> None:
    """Write one store atomically: a killed run must not leave a half-written cache behind."""
    import icechunk
    import shutil

    tmp = store_path.with_name(store_path.name + ".part")
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.parent.mkdir(parents=True, exist_ok=True)
    repo = icechunk.Repository.create(icechunk.local_filesystem_storage(str(tmp)))
    session = repo.writable_session("main")
    for name, cube in cubes.items():
        cube.to_zarr(session.store, group=name, mode="w")
    session.commit("decoded " + ", ".join(cubes))
    store_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(store_path, ignore_errors=True)
    tmp.replace(store_path)


def load_gfs(cache_dir: str, date: str, hour: int, lead: int, groups: dict, *,
             product: str = DEFAULT_PRODUCT, icechunk_dir: str | None = None,
             no_ssl_verify: bool = False, rebuild: bool = False, quiet: bool = True) -> dict:
    """Return ``{group: Dataset}`` for one cycle/lead, decoding the GRIB only on a cache miss.

    ``groups`` maps a cache group name to the MONETIO ``filters`` that select it, e.g.
    ``{"surface": SURFACE_FILTER, "soil": SOIL_FILTER}``.  A store that fails to open (truncated
    by a killed run, older layout) is rebuilt rather than treated as an error, so a month-long
    sweep is restartable.
    """
    store = icechunk_path(cache_dir, date, hour, lead, product, icechunk_dir)
    if store.is_dir() and not rebuild:
        try:
            cubes = _open_icechunk(store, groups)
            if not quiet:
                print(f"cache   {store.name}  {store}", flush=True)
            return cubes
        except Exception as exc:  # noqa: BLE001 - a bad cache is a miss, not a failure
            print(f"cache   {store} unreadable ({type(exc).__name__}: {exc}); rebuilding",
                  flush=True)

    import monetio

    (grib,) = ensure_gribs(cache_dir, date, hour, [lead], no_ssl_verify,
                           product=product, quiet=quiet)
    cubes = {name: monetio.load("gfs", files=[str(grib)], filters=filters)
             for name, filters in groups.items()}
    try:
        _write_icechunk(store, cubes)
    except Exception as exc:  # noqa: BLE001 - a read-only cache must not stop the run
        print(f"cache   could not write {store} ({type(exc).__name__}: {exc}); in-memory only",
              flush=True)
    return cubes


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Fetch GFS GRIBs from the public archive")
    ap.add_argument("--cache", required=True)
    ap.add_argument("--date", required=True, help="YYYYMMDD")
    ap.add_argument("--hour", type=int, required=True)
    ap.add_argument("--leads", default="0,3,6,12")
    ap.add_argument("--product", default=DEFAULT_PRODUCT, choices=sorted(PRODUCTS))
    ap.add_argument("--no-ssl-verify", action="store_true")
    args = ap.parse_args(argv)
    paths = ensure_gribs(
        args.cache, args.date, args.hour, parse_leads(args.leads), args.no_ssl_verify,
        product=args.product,
    )
    for path in paths:
        print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
