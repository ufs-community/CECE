# CECE Configuration Examples

This directory contains example YAML configuration files demonstrating various CECE capabilities and use cases.

## Example Descriptions

### cece_config_briggs.yaml
**Native Briggs Method via the Plume-Rise Framework**
- Original NOAA/CMAQ 5.3.1 35-layer meteorology profile and stack inputs
- Selects `plume_rise` with `method: briggs`
- Plume centerline height and conservative per-layer fractions
- Self-contained test fixture consumed by `test_briggs`, not the standalone driver
- See [Briggs physics and validation](../docs/briggs.md) for running instructions

### cece_config_ex1.yaml
**Basic Single Species Example**
- Simple CO emissions from a single MACCITY stream
- Global grid (4x4) with full longitude/latitude coverage
- 3-hour simulation (2020-01-01 00:00:00 to 03:00:00)
- Basic diagnostics output
- Good starting point for new users

### cece_config_ex2.yaml
**Regional Masking Example**
- CO emissions with hierarchical data sources (MACCITY + EMEP)
- European regional grid (8x6) focusing on Europe
- 2-hour simulation (2020-01-01 00:00:00 to 02:00:00)
- Demonstrates masking capability for regional overrides
- Shows field hierarchy and replacement operations

### cece_config_ex3.yaml
**Minimal Testing Configuration**
- Simplified CO emissions setup
- Minimal grid (2x2) for fast testing
- 1-hour simulation (2020-01-01 00:00:00 to 01:00:00)
- Basic stream configuration without timing parameters
- Useful for debugging and quick testing

### cece_config_ex4.yaml
**Physics Schemes Demonstration**
- NO emissions with physics scheme processing
- Demonstrates DayCycleAndSeasonVariation scheme
- 24-hour simulation (2020-01-01 00:00:00 to 2020-01-02 00:00:00)
- Shows physics scheme parameter configuration
- Medium resolution grid (6x4)

### cece_config_ex5.yaml
**Multi-Timestep Execution**
- Multi-species (CO + NO) emissions
- Two distinct data streams with different temporal handling
- 6-hour simulation (2020-01-01 00:00:00 to 06:00:00)
- Regional grid configuration (-135° to 135°)
- Production-ready configuration for multi-timestep runs

### cece_config_ex6.yaml
**Multi-Stream Emissions**
- Multiple NO emission sources (EDGAR + CEDS)
- Demonstrates additive emission operations
- 4-hour simulation (2020-01-01 00:00:00 to 04:00:00)
- Different data source temporal configurations
- Regional grid matching ex5

### cece_config_diagnostics.yaml
**Scheme Diagnostics Example**
- Uses `native_example` to produce `native_example_diag` (42 on every cell) and `native_example_multiplier`
- `diagnostics:variables` selects only `native_example_diag` for publication
- `output_interval_seconds: 7200` publishes every 2 hours on the 3600-second timestep
- `output.include_diagnostics: true` enables the file channel (and the coupled channel under the NUOPC app)
- The species list is empty, so the run isolates the diagnostic channel
- Runs with either `cece_standalone_driver` or `cece_nuopc_app`


### MEGAN3 GOCART Speciation

[cece_config_megan3_gocart.yaml](cece_config_megan3_gocart.yaml) selects the
GOCART mechanism and mapping files and writes `MEGAN_ISOP`, `MEGAN_LIMO`,
`MEGAN_MTPA`, and `MEGAN_MTPO` in kg m-2 s-1.

Replace its `/path/to` inputs with files on the specified grid. LIMO, MTPA,
and MTPO follow the offline HEMCO MEGANv2.1 GOCART lumping from explicit
MEGANv2.1 compound classes: LIMO = limonene; MTPA = α-pinene + β-pinene +
sabinene + 3-carene; MTPO = myrcene + t-β-ocimene + other monoterpenes. Each
class uses Guenther et al. (2012) Table 4 parameters. Emission factors come
from the `MEGAN_AEF` stream, which supplies a gridded `AEF_<CLASS>` field in
kmol compound m-2 s-1 for each active class (`AEF_ISOP`, `AEF_APIN`,
`AEF_BPIN`, `AEF_SABI`, `AEF_CARE`, `AEF_LIMO`, `AEF_MYRC`, `AEF_OCIM`,
`AEF_OMON`), so no scalar `default_aef` is configured. See
[the mapping](../docs/megan.md#gocart-biogenic-precursors-ufs-gcafs-v1).

With the standalone driver built, run from the repository root:

```bash
./build/bin/cece_nuopc_app examples/cece_config_megan3_gocart.yaml
```

## Configuration Sections

Standalone-driver examples include these configurable sections:

### Driver Configuration (`driver:`)
- `start_time`: Simulation start time (ISO8601 format, e.g. "2020-01-01T00:00:00")
- `end_time`: Simulation end time (ISO8601 format)
- `timestep_seconds`: Timestep in seconds (typically 3600 for 1-hour steps)

### Grid Configuration (`driver.grid:`)
- `nx`, `ny`: Grid dimensions
- `lon_min`, `lon_max`: Longitude bounds
- `lat_min`, `lat_max`: Latitude bounds

Grid configuration must be nested under `driver:` to take effect.

### Cell boundaries and geometry reconstruction

CECE reads supported cell boundaries automatically when the input provides
them, including CF rectilinear `lon`/`lat` bounds and supported UGRID/MPAS mesh
connectivity. Other supported SCRIP and FV3/UFS gridspec layouts are read by
their geometry adapters. These paths need no `geometry_reconstruction` setting.

For center-only files, reconstruction must be declared separately for each
grid that needs cell boundaries: under `driver:` for the destination, and on a
stream for its source. Choose exactly one of these YAML scalar values:

```yaml
none
rectilinear_midpoint
gaussian_latlon
curvilinear_approximate
```

`none` is the default and leaves cell boundaries uninferred. Supplied bounds
and supported geometry files are still used. For a named `F<N>` Gaussian
destination, CECE keeps the authoritative mesh generated by AXIS; no
reconstruction setting is needed. `gaussian_latlon` alone cannot infer weights
for arbitrary center-only grids. The options mean:

- `rectilinear_midpoint`: infer edges from separable 1-D longitude/latitude
  centers. Use for a known rectilinear grid such as MACCity 4x5.
- `gaussian_latlon`: declare Gaussian latitude bands when a supported geometry
  source supplies the needed Gaussian bounds or weights. This option alone does
  not derive them from arbitrary centers.
- `curvilinear_approximate`: estimate corners from 2-D curvilinear centers;
  this approximate geometry is not supported for conservative remapping.

Prefer file-provided bounds or a gridspec for conservative remapping. See
[the geometry input guide](../docs/mesh_file_input.md#geometry-reconstruction-policies)
for supported CF/UGRID forms and validation details.

### Data Stream Time Handling (`cece_data.streams[].cadence`)

Each stream chooses how its file records are matched to the simulation date-time:

- **`series`** (the default, used when `cadence` is omitted) — decode the file's CF
  time axis and bracket the simulation time against the actual record times.
  `cadence: daily` and `cadence: monthly` behave the same way but add a calendar
  arithmetic fallback when the axis cannot be decoded.
- **`hourly` / `weekly`** — climatological profiles indexed directly by hour-of-day
  (24 records) or day-of-week (7 records, 0 = Monday). The time axis is not read, so
  `taxmode`, `yearAlign`, `yearFirst`, and `yearLast` do not apply, but `tintalgo: linear`
  interpolates cyclically within the profile.
  See the CAMS-TEMPO streams in `cece_config_ex1.yaml` and `cece_config_ex7.yaml`.
- **`stepwise`** — ignore time entirely and walk the record index one step at a time.

`taxmode` (`cycle`, `extend`, `limit`) controls what happens when the simulation time
falls outside the file's coverage, and `yearAlign` names the simulation year that lines
up with the file's first year. See
[docs/configuration.md](../docs/configuration.md#record-selection-cadence) for the
complete reference.

> Omitting `cadence` used to mean step-index cycling; it now means `series`. Set
> `cadence: stepwise` to restore the old behavior.

## Usage

**Simplified Command (Recommended):**
```bash
./setup.sh -c "cd /work && ./build/bin/cece_nuopc_app examples/cece_config_exN.yaml"
```

**Legacy Command (Still Supported):**
```bash
./setup.sh -c "cd /work && ./build/bin/cece_nuopc_app driver.cfg examples/cece_config_exN.yaml"
```

Replace `N` with the example number (1-6).

## Notes

- **Fully configurable** - Both timing and grid parameters read from YAML
- **Examples are self-contained** - Just specify the YAML file
- **Flexible timing** - Each example has different simulation durations for different use cases
- **No `.cfg` files needed** - All configuration in YAML format
