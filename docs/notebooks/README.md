# Notebook index

| Notebook | Runtime | What it is |
|---|---|---|
| [fengsha.ipynb](./fengsha.ipynb) | host kernel | FENGSHA driven by a synthetic atmospheric column; shows the scheme in isolation. |
| [fengsha_gfs.ipynb](./fengsha_gfs.ipynb) | `cece-gfs` kernel in `cece/cece-dev`, or `.venv-cece` on Gaea | FENGSHA driven by real GFS data decoded through MONETIO on the **0.25°** grid, run with the brittle-impaction flux **on and off** so the two total fluxes can be compared. The committed case is **July 2026, 3-hourly** (248 samples, built from the four GFS cycles plus `f003`); decoded cubes are cached in local Icechunk stores so re-runs skip the GRIB decode. Scheme options and the driver window come from [fengsha_gfs_kok.yaml](./fengsha_gfs_kok.yaml) and [fengsha_gfs_webb.yaml](./fengsha_gfs_webb.yaml); the notebook reads no environment variables, so those two files are the scheme's only configuration source — edit them and re-run. See [gfs-docker.md](./gfs-docker.md) for the launcher, the cache and the container path. |
