# Configuration Reference

## Grid geometry and regridding

CECE handles each grid in three stages: it loads and owns the geometry, checks
the selected regridding method's prerequisites, then builds or reuses a plan.
Center-only geometry remains valid for methods that need sample positions;
conservative methods require compatible, trusted cell boundaries and area
semantics. Invalid or unsupported combinations fail during prerequisite
validation, before plan generation.

The current capability boundary is:

| Geometry and method | Support |
| --- | --- |
| Center-only source and destination with nearest-neighbor | Host sample-position interpolation |
| Compatible host constant-latitude strip geometry | First-order conservative |
| Compatible reviewed spherical/great-circle geometry | Conservative methods supported by AXIS |
| Mixed or unspecified conservative models, strip second-order, device strip | Rejected during prerequisite validation |

Plans are keyed by loaded source geometry revision, target geometry/settings,
canonical method, backend, and destination row partition. A changed file
signature or geometry produces a new plan; endpoint data tied to a replaced
plan is invalidated when the new plan is collectively ready. A source file
replaced while preserving its size and modification time requires an explicit
reload or process restart so CECE reads a new snapshot.

The local `data/speciation/MACCity_4x5.nc` file is only a negative fixture: it
contains a latitude center at 91 degrees and has no cell bounds. CECE does not
enable MACCity reconstruction from this fixture. Configure authoritative
geometry only after verifying the input version and checksum, bounds, domain
and seam, ordering, and independent area evidence.

CECE is configured using a YAML file, typically named `cece_config.yaml`. This file defines the species to be processed, the source of data, and the active physics schemes.

## Top-Level Structure

This outline shows where each kind of configuration belongs. Sections are optional; include only the ones your run uses.

<!-- cece-validate: overview -->
```yaml
driver:
  # ... driver timing and execution configuration ...
  grid:
    # ... computational grid specification ...

meteorology:
  # ... meteorological field name mappings ...

scale_factors:
  # ... scale factor name mappings ...

masks:
  # ... mask name mappings ...

temporal_profiles:
  # ... periodic scaling factors (diurnal, weekly, etc.) ...

local_time:
  # ... opt-in per-cell UTC-to-local time conversion (default: disabled) ...

species:
  # ... species definitions ...

physics_schemes:
  # ... list of active physics schemes ...

diagnostics:
  # ... diagnostic settings and output configuration ...

cece_data:
  # ... data stream settings ...

output:
  # ... NetCDF output configuration ...

nuopc:
  # ... field-coupling export/import declarations (optional) ...
```

---

## `driver`

The `driver` section configures the execution timing and control parameters for CECE simulations.

| Key | Type | Description |
| --- | --- | --- |
| `start_time` | String | Simulation start time in ISO 8601 format (e.g., "2020-01-01T00:00:00") |
| `end_time` | String | Simulation end time in ISO 8601 format |
| `timestep_seconds` | Integer | Base time step duration in seconds. All component refresh intervals must be integer multiples of this value. |
| `stacking_refresh_interval_seconds` | Integer | (Optional) Stacking engine execution interval in seconds. Must be a positive multiple of `timestep_seconds`. Default: `0` (use `timestep_seconds`). |
| `amio_worker_threads` | Integer | (Optional) Number of AMIO background I/O worker threads. Must be ≥ 1 when explicitly set; nonpositive values are rejected. Default: `1` when omitted. Used as the fallback when `output.amio_worker_threads` is omitted. |
| `amio_staging_buffer_count` | Integer | (Optional) Number of AMIO staging buffers for offline input reads. Must be ≥ 1 when explicitly set; nonpositive values are rejected. Default: `8` when omitted. Increase to 16 for large global files if AMIO reports staging backpressure. |

**Example:**
```yaml
driver:
  start_time: "2020-01-01T00:00:00"
  end_time: "2020-01-01T06:00:00"
  timestep_seconds: 300                      # 5-minute base timestep
  stacking_refresh_interval_seconds: 3600    # Stacking runs hourly
```

---

## Clock Refresh Intervals

CECE supports independent refresh intervals for each component (physics schemes, data streams, and the stacking engine). This allows fast-responding schemes like biogenics to run every few minutes while slower-changing data streams ingest hourly, reducing unnecessary computation.

### How It Works

- The `timestep_seconds` in the `driver` section defines the base clock cadence.
- Each component can declare a `refresh_interval_seconds` that must be a positive integer multiple of `timestep_seconds`.
- Components without a `refresh_interval_seconds` (or with value `0`) default to the base timestep — they run every step, preserving backward compatibility.
- On the first timestep, all components execute regardless of their interval (first-step guarantee).
- The stacking engine always executes after all other due components in a given step.

### Configuration

Add `refresh_interval_seconds` to individual physics schemes or data streams, and `stacking_refresh_interval_seconds` to the driver section:

```yaml
driver:
  timestep_seconds: 300                      # 5-minute base
  stacking_refresh_interval_seconds: 3600    # Stacking runs hourly

physics_schemes:
  - name: "megan"
    language: "cpp"
    refresh_interval_seconds: 300            # Every base step (5 min)
    options: { ... }

  - name: "sea_salt_geos12"
    language: "cpp"
    refresh_interval_seconds: 1800           # Every 30 min
    options: { ... }

cece_data:
  streams:
    - name: "ANTHROPOGENIC"
      file: "/data/CEDS_2020.nc"
      refresh_interval_seconds: 3600         # Ingest hourly
```

### Validation

At startup, the clock validates all intervals. Errors are raised if:

- An interval is not a positive integer
- An interval is not an integer multiple of `timestep_seconds`

Error messages name the offending component for easy debugging.

### Backward Compatibility

Existing configurations without any `refresh_interval_seconds` fields continue to work unchanged — all components run every timestep, identical to previous behavior.

---

## `grid`

The `grid` section defines the computational domain and resolution. It must be nested under `driver:`.

For file-backed destination geometry, `driver.gridspec_file` selects the cell
geometry file. Optional `driver.longitude_variable` and
`driver.latitude_variable` override the center-coordinate variable names. Set
`driver.geometry_reconstruction` only for center-only grids and only when the
declared model matches the grid. The accepted values and their assumptions are
described in [GRIDSPEC and geometry input](mesh_file_input.md#geometry-reconstruction-policies).
The default `none` does not infer boundaries from centers. Reconstruction
settings also apply to a generated destination grid. For named `F<N>` Gaussian
destinations, CECE retains the full mesh generated by AXIS `NamedGridRegistry`;
the named grid already supplies authoritative boundaries, so no reconstruction
setting is needed. `gaussian_latlon` alone cannot infer Gaussian weights for an
arbitrary center-only grid.
The exact accepted values are `none` (default), `rectilinear_midpoint`,
`gaussian_latlon`, and `curvilinear_approximate`. Set the option under `driver`
for destination geometry or on an individual `cece_data.streams` entry for that
stream's source geometry. Supported CF bounds and gridspec cell geometry are
loaded automatically and do not require reconstruction.

Geometry handling has three stages: CECE loads ordered centers and any selected
cell boundaries; it checks the selected method against both grids; then it
builds the regrid plan. Nearest-neighbor uses the loaded sample positions and
does not require polygons. Bilinear and bicubic require supported structured
source stencils. Conservative mapping requires trusted boundaries and a
boundary/area model pair that is consistent *within each grid*; source and
destination grids may use different models (for example a rectilinear
constant-latitude inventory onto a cubed-sphere target), because AXIS clips
the prepared cell polygons exactly on the sphere. Approximate curvilinear
reconstruction does not qualify. Current verified strip support is host
first-order only.
Unknown methods and selected geometry read/validation failures stop processing
with a stage-specific diagnostic.

Plans and temporal endpoint results are reused within the driver while the
canonical method, backend, destination row partition, and geometry revisions
remain the same. Replacing a plan invalidates endpoint buffers attached to
that plan. Destination revisions include a digest of the ordered coordinates
and geometry settings. Source geometry revisions currently use the file path,
size, and modification time; ordinary file replacements invalidate the plan
while preserving AMIO handle reuse. If a geometry file is rewritten while
preserving both size and modification time, restart the driver to force a new
geometry load. Content hashing for that rare case remains future work.

| Key | Type | Description |
| --- | --- | --- |
| `grid_name` | String | (Optional) Named grid identifier (e.g., `"F360"`, `"R180"`). When set, `nx` and `ny` are auto-computed from the AXIS NamedGridRegistry. Supported families: `F` (regular Gaussian) and `R` (regular lat-lon). The number indicates resolution (e.g., `F360` → 1440×720). |
| `nx` | Integer | Number of grid points in longitude (x-direction). Auto-computed if `grid_name` is set. |
| `ny` | Integer | Number of grid points in latitude (y-direction). Auto-computed if `grid_name` is set. |
| `nz` | Integer | (Optional) Number of vertical levels. Default: `1`. |
| `lon_min` | Float | (Optional) Western boundary longitude [degrees]. Default: `-180.0`. |
| `lon_max` | Float | (Optional) Eastern boundary longitude [degrees]. Default: `180.0`. |
| `lat_min` | Float | (Optional) Southern boundary latitude [degrees]. Default: `-90.0`. |
| `lat_max` | Float | (Optional) Northern boundary latitude [degrees]. Default: `90.0`. |

**Example (explicit dimensions):**
```yaml
driver:
  grid:
    nx: 144           # 2.5° longitude resolution
    ny: 91            # 2° latitude resolution
    nz: 72            # 72 vertical levels
    lon_min: -180.0
    lon_max: 177.5
    lat_min: -90.0
    lat_max: 90.0
```

**Example (named grid):**
```yaml
driver:
  grid:
    grid_name: "F360"   # Regular Gaussian 1440×720
    nz: 72
```

---

## `meteorology`

Maps CECE internal field names to external data source field names for meteorological inputs.

**Example:**
```yaml
meteorology:
  temperature: air_temperature      # Map internal "temperature" to ESMF field "air_temperature"
  wind_speed: surface_wind_speed
  pressure: surface_pressure
  humidity: specific_humidity
```

---

## `scale_factors`

Maps CECE internal scale factor names to external field names for dynamic scaling.

**Example:**
```yaml
scale_factors:
  hourly_factor: HOURLY_SCALFACT
  monthly_factor: MONTHLY_SCALFACT
  emission_factor: EMISSION_SCALE
```

---

## `masks`

Maps CECE internal mask names to external field names for geographical masking.

**Example:**
```yaml
masks:
  land_mask: LAND_FRACTION
  urban_mask: URBAN_FRACTION
  water_mask: WATER_FRACTION
  vegetation_mask: VEGETATION_FRACTION
```

---

## `temporal_profiles`

Defines time-varying scale factors for diurnal, weekly, and seasonal cycles.

### Profile Types

- **Diurnal**: 24 values (hourly scale factors for 0-23 hours)
- **Weekly**: 7 values (daily scale factors for Sunday-Saturday, index 0=Sunday)
- **Seasonal**: 12 values (monthly scale factors for January-December)

**Example:**
```yaml
temporal_profiles:
  traffic_diurnal: [0.5, 0.3, 0.2, 0.3, 0.6, 1.2, 1.8, 1.5, 1.2, 1.0, 1.1, 1.2,
                    1.3, 1.2, 1.3, 1.5, 1.8, 2.0, 1.8, 1.5, 1.2, 1.0, 0.8, 0.6]
  weekday_pattern: [0.8, 1.2, 1.2, 1.2, 1.2, 1.0, 0.7]  # Sun-Sat
  seasonal_biomass: [0.5, 0.3, 0.8, 1.5, 2.0, 1.8, 1.2, 1.5, 2.2, 1.8, 0.8, 0.6]
```

---

## `local_time`

Opt-in feature that converts UTC to **local standard time per grid cell** so that
temporal cycles (`diurnal_cycle`, `weekly_cycle`, `seasonal_cycle`) can be
evaluated at local time. Note this is civil clock time per time zone, not local
solar time (which is based on Sun position). It is **disabled by default**; with
the feature off (or when a layer omits `use_local_time`) behavior is
bit-identical to a pre-feature run.

| Key | Type | Description |
| --- | --- | --- |
| `enabled` | Boolean | Master switch. When `false` (default) or the section is absent, the grid file is never opened and no memory is allocated. |
| `grid_file` | String | Path to the RLE-compressed UTC-offset grid (e.g. `data/utc_grid_720r.rle`). Defaults to `data/utc_grid_720r.rle` when empty. |

**Example:**
```yaml
local_time:
  enabled: true
  grid_file: data/utc_grid_720r.rle

temporal_profiles:
  traffic_diurnal: [0.5, 0.3, 0.2, 0.3, 0.6, 1.2, 1.8, 1.5, 1.2, 1.0, 1.1, 1.2,
                    1.3, 1.2, 1.3, 1.5, 1.8, 2.0, 1.8, 1.5, 1.2, 1.0, 0.8, 0.6]

species:
  co:
    - field: "traffic_co"
      operation: "add"
      diurnal_cycle: "traffic_diurnal"
      use_local_time: true   # this layer scales at local time
    - field: "background_co"
      operation: "add"       # UTC scaling (unchanged behavior)
```

### How it works

- The grid file is decoded **once** at initialization into a dense cosine-reduced
  raster of signed UTC offsets (quarter-hour precision, produced by
  `scripts/utcoffset_generator.py` from each time zone's standard offset):
  1440 uniform
  0.125° latitude rows whose column count tapers toward the poles
  (`ncol = max(4, 4·round(720·cos lat))`), giving ~14 km ground resolution
  everywhere at 36% fewer cells than a full regular grid. Each rank
  keeps only a read-only band-local device array of its own cells' offsets.
- Each cell uses the **nearest grid cell** (no interpolation). Every point on
  Earth carries a UTC offset, including the oceans (the offset of the time zone
  covering the point, e.g. an `Etc/GMT±n` ocean zone); only genuinely unresolved
  points fall back to offset 0, i.e. UTC.
- Offsets are **standard (non-DST) time all year round**: a zone that observes
  daylight saving time is not shifted in its summer. Each zone's standard offset
  is the smaller of its offsets in mid-January and mid-July, which gives the
  non-DST offset in both hemispheres (for example Sydney +10, Auckland +12,
  Santiago −4, Dublin +0, Casablanca +1).
- Local hour / day-of-week / month are derived with integer arithmetic and
  correct date rollover (a −8 h offset at 02:00 UTC yields 18:00 the previous
  local day, and the weekly cycle follows the local day).
- **All outputs remain UTC**: NetCDF time axes, provenance records, and log
  timestamps are untouched — local time is an internal computation input only.
- **Fail fast when enabled**: if the feature is enabled but the grid file is
  missing or corrupt, initialization fails with an error — a partial or absent
  grid is never silently used. (Layers that set `use_local_time` while the
  feature is disabled are also rejected at parse time.)
- The offset source sits behind a provider interface (`IUtcOffsetProvider`),
  so a future DST-aware / time-varying source can replace the static grid
  without any configuration-schema or consumer changes.

See [examples/cece_config_localtime.yaml](../examples/cece_config_localtime.yaml)
for a self-contained runnable example (an identity diurnal profile reveals the
local hour actually used per cell).

For gridded weekly factors read from a data stream (for example CAMS-TEMPO), the
layer option does not apply; set `use_local_time` on the stream instead. See
[Local-weekday weekly profiles](#local-weekday-weekly-profiles-use_local_time).

---

## `species`

The `species` block defines the emission targets and the layers that contribute to them. This is the core configuration section that determines how different emission sources are combined.

### Layer Properties

| Key | Type | Description |
| --- | --- | --- |
| `field` | String | Name of the input field from a configured data stream or the Import State. |
| `operation` | String | How to combine with existing data: `add` or `replace` |
| `scale` | Float | Base scaling factor (Default: `1.0`) |
| `category` | String | Logical grouping for layers (e.g., "anthropogenic", "biogenic") |
| `hierarchy` | Integer | Priority within category. Higher values take precedence |
| `mask` | String | (Optional) Name of geographical mask field |
| `scale_fields` | List | (Optional) List of dynamic scaling field names |
| `diurnal_cycle` | String | (Optional) Reference to temporal profile for diurnal scaling |
| `weekly_cycle` | String | (Optional) Reference to temporal profile for weekly scaling |
| `seasonal_cycle` | String | (Optional) Reference to temporal profile for seasonal scaling |
| `use_local_time` | Boolean | (Optional) Evaluate this layer's temporal cycles at each cell's **local** time instead of UTC (requires the global `local_time.enabled`; configuring it while the feature is disabled is a parse error; Default: `false`) |

### Vertical Distribution Properties

`vdist` is an optional map nested under a species layer. Set the keys that apply to the selected method.

| Key | Type | Description |
| --- | --- | --- |
| `method` | String | Distribution method: `single` (default), `range`, `pressure`, `height`, or `pbl`. |
| `layer_start` | Integer | Zero-based layer index for `single`, or inclusive first index for `range`. Default: `0`. |
| `layer_end` | Integer | Inclusive last zero-based layer index for `range`. Default: `0`. |
| `p_start` | Float | Lower pressure bound in Pa for `pressure`. Default: `0.0`. |
| `p_end` | Float | Upper pressure bound in Pa for `pressure`. Default: `0.0`. |
| `h_start` | Float | Lower altitude bound in meters for `height`. Default: `0.0`. |
| `h_end` | Float | Upper altitude bound in meters for `height`. Default: `0.0`. |

### Complete Example

```yaml
species:
  # Multi-layer CO with hierarchy and scaling
  co:
    - field: "global_co_inventory"
      operation: "add"
      scale: 1.0
      category: "anthropogenic"
      hierarchy: 1
      mask: "land_mask"
      scale_fields: ["temperature"]
      diurnal_cycle: "traffic_diurnal"

    - field: "regional_co_override"
      operation: "replace"           # Overrides global inventory
      scale: 1.2
      category: "anthropogenic"
      hierarchy: 10                  # Higher priority
      mask: "regional_mask"
      vdist:
        method: pbl

  # Aircraft NOx with vertical distribution
  nox:
    - field: "surface_nox"
      operation: "add"
      category: "anthropogenic"
      hierarchy: 1
      vdist:
        method: pbl                 # Distribute in boundary layer

    - field: "aircraft_nox"
      operation: "add"
      category: "transportation"
      hierarchy: 1
      vdist:
        method: height             # Distribute by altitude
        h_start: 8000.0            # 8 km
        h_end: 12000.0             # 12 km

  # Biogenic emissions with environmental scaling
  isoprene:
    - field: "base_isoprene"
      operation: "add"
      category: "biogenic"
      hierarchy: 1
      scale_fields: ["temperature", "par", "lai"]
      mask: "vegetation_mask"
      diurnal_cycle: "biogenic_diurnal"
      seasonal_cycle: "growing_season"

temporal_profiles:
  traffic_diurnal: [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
                    1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
  biogenic_diurnal: [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
                     1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
  growing_season: [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
```

---

## `physics_schemes`

List of physics schemes to instantiate and execute during the Run phase. Physics schemes can generate new emissions or modify existing ones based on environmental conditions.

| Key | Type | Description |
| --- | --- | --- |
| `name` | String | Registered scheme name (e.g., "sea_salt_geos12", "megan", "dust") |
| `language` | String | Implementation language: `cpp` or `fortran` |
| `refresh_interval_seconds` | Integer | (Optional) Execution interval in seconds. Must be a positive multiple of `timestep_seconds`. Default: `0` (use `timestep_seconds`, i.e., run every step). |
| `options` | Map | Scheme-specific configuration parameters |

### Available Physics Schemes

| Scheme Name | Description | Key Parameters |
| ----------- | ----------- | -------------- |
| `sea_salt_geos12` | [Size-resolved marine aerosol emissions (GEOS-12)](sea_salt.md) | `mechanism_file`, `speciation_dataset`, `weibull_flag` |
| `megan` | [Biogenic isoprene emissions](megan.md), with `megan21` (legacy alias `native`) and `hemco_3_12_1` methods | `megan_method`, `aef`, `hemco_co2_inhibition`, history settings |
| `megan3` | [MEGAN3-class C++ biogenic emissions and chemical speciation](megan.md#megan3-multi-species-multi-class); bulk runtime activity factors, not complete upstream MEGAN3 parity | `mechanism_file`, `speciation_file`, `emission_classes` |
| `bdsnp` | [Berkeley-Dalhousie Soil NOx Parameterization (BDSNP) or YL95 soil NO emissions](soil_nox.md) | `soil_no_method`, `use_soil_temperature` |
| `dust` | Mineral dust emissions | `particle_density`, `tuning_factor` |
| `lightning` | Lightning NOx production | `yield_land`, `yield_ocean` |
| `volcano` | Volcanic SO₂ emissions | `target_location`, `emission_rate` |
| `dms` | Ocean DMS emissions | `schmidt_coeffs`, `transfer_velocity` |

The C++ `bdsnp` scheme accepts two `soil_no_method` values:

- `bdsnp` (default): the validated effective-input, stateless BDSNP
  calculation; and
- `yl95`: the Yienger and Levy (1995) calculation.

Unknown method names are rejected.

Canonical `bdsnp` requires scalar temperature, soil moisture, arid and
non-arid fractions, LAI, wind-speed squared, solar-zenith cosine, fertilizer,
deposited-N, and pulse-factor fields. It also requires exactly 24 layers for
`soilnox_land_fractions` and `soilnox_canopy_nox`, and writes both
`soil_nox_emissions` and `soil_nox_fertilizer_emissions`. All scalar fields and
both outputs must have exactly one level and the same horizontal dimensions.

Pulse, canopy, fertilizer, and deposited-N are supplied effective inputs. The
legacy `bdsnp_fortran` scheme does not implement this contract and is not
equivalent to canonical C++ `bdsnp`. See
[BDSNP Soil NO Emissions](soil_nox.md) for the complete field contract.

**Example:**
```yaml
physics_schemes:
  - name: "sea_salt_geos12"
    language: "cpp"
    options:
      mechanism_file: data/speciation/spc_gocart.yaml   # Per-bin properties
      speciation_file: data/speciation/map_gocart.yaml  # Aerosol bin map
      speciation_dataset: SEASALT                           # Bins to emit
      weibull_flag: false                                   # Weibull wind correction
      scale_factor: 1.0                                     # Global tuning factor

  - name: "megan"
    language: "cpp"
    options:
      temperature_standard: 303.15    # Standard temperature [K]
      par_conversion: 4.6             # W/m² to μmol/m²/s conversion

  - name: "dust"
    language: "cpp"
    options:
      g_constant: 980.665             # Gravitational acceleration [cm/s²]
      air_density: 1.25e-3            # Air density [g/cm³]
      particle_density: 2.5           # Dust density [g/cm³]
      tuning_factor: 9.375e-10        # Emission tuning coefficient
```

---

## Speciation Files (SPC and MAP)

The MEGAN3 scheme uses two external YAML files to define chemical mechanism speciation. This allows switching between mechanisms (CB6, RACM2, SAPRC07, CRACMM2) at runtime without recompilation.

### SPC File — Mechanism Species Definition

Defines the target mechanism species and their molecular weights. Uses the MICM/OpenAtmos format.

**Format:**

```yaml
name: <mechanism_name>
species:
  - name: <species_name>
    molecular weight [kg mol-1]: <value>
  - name: <species_name>
    molecular weight [kg mol-1]: <value>
```

**Example** (`data/speciation/spc_cb6.yaml`):

```yaml
name: CB6_AE7
species:
  - name: ISOP
    molecular weight [kg mol-1]: 0.06812
  - name: TERP
    molecular weight [kg mol-1]: 0.13623
  - name: PAR
    molecular weight [kg mol-1]: 0.01443
  - name: MEOH
    molecular weight [kg mol-1]: 0.03204
  - name: "NO"
    molecular weight [kg mol-1]: 0.03001
  - name: CO
    molecular weight [kg mol-1]: 0.02801
  # ... up to 36 species for CB6
```

**Rules:**
- `name` key is required (mechanism identifier)
- Each species must have `name` (string) and `molecular weight [kg mol-1]` (positive number)
- Quote `"NO"` to prevent YAML 1.1 boolean interpretation

### MAP File — Speciation Mappings

Defines how emission classes map to mechanism species with per-class scale factors. Uses a dataset-oriented format supporting multiple emission sources.

**Format:**

```yaml
mechanism: <mechanism_name>
datasets:
  <dataset_name>:
    <mechanism_species>:
      <emission_class>: <scale_factor>
      <emission_class>: <scale_factor>
    <mechanism_species>:
      <emission_class>: <scale_factor>
```

**Example** (`data/speciation/map_cb6.yaml`):

```yaml
mechanism: CB6_AE7
datasets:
  MEGAN:
    ISOP:
      ISOP: 1.0
    TERP:
      MT_PINE: 0.5
      MT_ACYC: 0.3
      MT_CAMP: 0.1
      MT_SABI: 0.05
      MT_AROM: 0.05
    MEOH:
      MEOH: 1.0
    SESQ:
      SQT_HR: 0.7
      SQT_LR: 0.3
    "NO":
      "NO": 1.0
    CO:
      CO: 1.0
```

**Rules:**
- `mechanism` key is required and must match the SPC file's `name`
- `datasets` section is required; each key is a dataset name (e.g., `MEGAN`)
- Each mechanism species entry maps emission class names to positive scale factors
- Valid emission classes: `ISOP`, `MBO`, `MT_PINE`, `MT_ACYC`, `MT_CAMP`, `MT_SABI`, `MT_AROM`, `NO`, `SQT_HR`, `SQT_LR`, `MEOH`, `ACTO`, `ETOH`, `ACID`, `LVOC`, `OXPROD`, `STRESS`, `OTHER`, `CO`, and the explicit MEGANv2.1 compound classes `APIN`, `BPIN`, `SABI`, `CARE`, `LIMO`, `MYRC`, `OCIM`, `OMON`, `FARN`
- All mechanism species referenced in the MAP must exist in the SPC file

### Using SPC/MAP with MEGAN3

Reference the speciation files in the MEGAN3 scheme configuration:

The [MEGAN example](../examples/cece_config_megan3.yaml) supplies a standalone
template. See [MEGAN method selection](megan.md#standalone-driver-setup) for
the alternative single-species configurations; do not schedule two `megan`
instances to select different methods in one run.

MEGAN3 class AEFs, including `default_aef` and imported `AEF_<CLASS>`
fields, are amount fluxes in kmol class m⁻² s⁻¹. The speciation engine applies
the target-species molecular weight in kg kmol⁻¹ to produce output mass fluxes
in kg m⁻² s⁻¹. Convert a mass-basis AEF to an amount-basis AEF before supplying
it to MEGAN3.

```yaml
physics_schemes:
  - name: bdsnp
    options:
      # Use the compact YL95 coupling here. Canonical BDSNP requires the full
      # effective-input contract documented in docs/soil_nox.md.
      soil_no_method: yl95

  - name: megan3
    options:
      mechanism_file: data/speciation/spc_cb6.yaml
      speciation_file: data/speciation/map_cb6.yaml
      speciation_dataset: MEGAN
      co2_concentration: 415.0
      emission_classes:
        ISOP:
          ldf: 0.9996
          ct1: 95.0
          cleo: 2.0
          beta: 0.13
          default_aef: 1.0e-9  # kmol ISOP m-2 s-1
        MT_PINE:
          ldf: 0.10
          ct1: 80.0
          cleo: 1.83
          beta: 0.10
          default_aef: 3.0e-10  # kmol MT_PINE m-2 s-1
        # ... remaining 17 classes
```

The current C++ MEGAN3 speciation engine writes `MEGAN_ISOP`, `MEGAN_TERP`,
and the other `MEGAN_`-prefixed species names directly. Select these names in
`output.fields`; `output_mapping` does not rename the engine's species outputs.

The speciation engine computes each output species as:

```
output[TERP] = (class_total[MT_PINE] × 0.5 + class_total[MT_ACYC] × 0.3 + ...) × MW[TERP]
```

### Shipped Mechanism Files

| Mechanism | SPC File | MAP File | Species Count |
| --- | --- | --- | --- |
| CB6_AE7 | `data/speciation/spc_cb6.yaml` | `data/speciation/map_cb6.yaml` | 36 |
| RACM2 | `data/speciation/spc_racm2.yaml` | `data/speciation/map_racm2.yaml` | 43 |
| SAPRC07 | `data/speciation/spc_saprc07.yaml` | `data/speciation/map_saprc07.yaml` | 38 |
| CRACMM2 | `data/speciation/spc_cracmm.yaml` | `data/speciation/map_cracmm.yaml` | 56 |
| GOCART | `data/speciation/spc_gocart.yaml` | `data/speciation/map_gocart.yaml` | 9 (4 biogenic species for `megan3`, 5 sea salt aerosol bins for `sea_salt_geos12`) |

### Adding a Custom Mechanism

1. Create an SPC file with your mechanism species and molecular weights (kg/mol)
2. Create a MAP file with a `MEGAN` dataset mapping MEGAN3 emission classes to your species
3. Set `mechanism_file` and `speciation_file` in the MEGAN3 config to your file paths

---

## `diagnostics`

Selects which diagnostics registered by physics schemes are published, and how
often. Schemes declare the fields (see
[Diagnostic Fields](physics_scheme_development.md#diagnostic-fields)); this
section chooses which of them leave the model.

Nothing in this section takes effect until `output.include_diagnostics` is
`true`. With the opt-in absent or `false`, the block is dormant configuration
and output is identical to a run that has no `diagnostics:` section at all.
When it is on, one selection drives both channels: the standalone NetCDF file
and the NUOPC coupled export state.

> **Changed behavior:** `diagnostics:variables` used to hold species names —
> the old example listed `co`, `nox`, and similar, and many existing configs
> still do. It is now a filter over the diagnostic names that schemes
> register. With the opt-in on, a species name is rejected by the collision
> check below; with the opt-in off, the Python config validator reports it as
> a warning so a pre-migration block is surfaced before it becomes an error.

> **What selection filters:** the `variables` selection and the publication
> cadence filter only what leaves the model. A scheme still registers — and
> computes — every diagnostic it declares on every step, whether or not the
> name is selected. Nothing is skipped for an unselected diagnostic; skipping
> the computation behind the selection is a possible future optimization, not
> current behavior.

| Key | Type | Description |
| --- | --- | --- |
| `variables` | List | (Optional) Selection filter over the diagnostic names registered by schemes — not species names. Non-empty: publish exactly these names, in the order the schemes registered them. Empty or absent: publish every registered diagnostic. A name no scheme registered is not fatal: the run logs a warning naming it at the first publication attempt and skips it. |
| `output_interval_seconds` | Integer | (Optional) Publication cadence in seconds. Default `0`: publish at every output-file write. `> 0`: publish only once at least this many seconds have elapsed since the previous publish; the first write always publishes. Must be an integer multiple of `driver.timestep_seconds`. |
| `output_interval` | Integer | (Optional) Deprecated alias for `output_interval_seconds`. When both are present, `output_interval_seconds` wins. |
| `grid_type` | String | (Optional) Default `"native"`. Parsed but not implemented — see [Diagnostic Grid Keys](#diagnostic-grid-keys). |
| `grid_file` | String | (Optional) Path to an ESMF mesh file. Parsed but not implemented. |
| `nx` | Integer | (Optional) Default `0`. Parsed but not implemented. |
| `ny` | Integer | (Optional) Default `0`. Parsed but not implemented. |

### Enablement and Precedence

`output.enabled` decides whether files are written at all,
`output.include_diagnostics` decides whether diagnostics are published, and
`diagnostics:variables` decides which names. The two channels combine them as
follows.

| `output.enabled` | `output.include_diagnostics` | `diagnostics:variables` | File channel | Coupled channel (NUOPC cap) |
| --- | --- | --- | --- | --- |
| `false` | `false` | any | off | off |
| `true` | `false` | any | off — species and configured fields only | off |
| `false` | `true` | any | off — no files are written at all | **on** — every registered diagnostic, or the selected ones |
| `true` | `true` | empty or absent | on — every registered diagnostic | on — every registered diagnostic |
| `true` | `true` | non-empty | on — selected names only | on — selected names only |

The channels are independent. Coupled export without file output is a valid
configuration that writes no file, and a standalone run never exercises the
coupled column.

The opt-in lives under `output` for historical reasons: it gated the
diagnostic variables in the written files before the coupled export channel
existed. Placing a switch for a coupled-only feature under `output` reads
oddly, but `output.enabled: false` with `include_diagnostics: true` is
deliberate — it turns the coupled channel on while writing no files, because
the coupled export never writes anything; only `output.enabled` controls file
writes.

### Validation

These checks run while the configuration is parsed and abort the run before any
compute. They fire only when `output.include_diagnostics` is `true`: a dormant
block is never validated, so a config that carries a `diagnostics:` section but
leaves the opt-in off keeps loading exactly as it does today.

| Rule | Condition | The error message contains |
| --- | --- | --- |
| The interval is not negative | `output_interval_seconds < 0` | the key and the value: `diagnostics.output_interval_seconds must be >= 0; got -100.` |
| The interval divides the clock | `output_interval_seconds > 0` and not an integer multiple of `driver.timestep_seconds` | both values: `diagnostics.output_interval_seconds (5400) must be a multiple of driver.timestep_seconds (3600).` |
| No collision with a coordinate | a `variables` entry is one of `lon`, `lat`, `lev`, `time`, `lon_bnds`, `lat_bnds`, `mesh` | the offending name: `diagnostics:variables entry 'lat' collides with a reserved coordinate variable name.` |
| No collision with a species | a `variables` entry is a species declared in `species:` | the offending name: `diagnostics:variables entry 'co' collides with a declared species name.` |
| Nothing to publish | `output.include_diagnostics` is `true` but no scheme registers a diagnostic | not an error: a valid no-op, reported by the initialization line counting registered fields (`Diagnostic manager bound; 0 diagnostic field(s) registered`) |

### Diagnostic Grid Keys

`grid_type`, `grid_file`, `nx`, and `ny` are accepted and stored by the parser,
but v1 implements no regridding behind them. Diagnostics are always published on
the grid the run already has: `driver.grid` for the standalone driver, the grid
provided by the parent component for the NUOPC cap. Setting these keys is
silently ignored, so do not rely on them to change resolution.

**Example:**

The complete runnable configuration is
[examples/cece_config_diagnostics.yaml](../examples/cece_config_diagnostics.yaml):

```yaml
driver:
  start_time: "2020-06-01T00:00:00"
  end_time: "2020-06-01T06:00:00"
  timestep_seconds: 3600
  grid:
    nx: 4
    ny: 4
    nz: 1

# No species/emissions streams: this example isolates the diagnostic channel.
species: {}
cece_data:
  streams: []

physics_schemes:
  - name: native_example

diagnostics:
  output_interval_seconds: 7200 # publish every 2h (multiple of 3600)
  variables: [native_example_diag]

output:
  enabled: true
  include_diagnostics: true # honored opt-in for the file channel
  directory: ./cece_output
  filename_pattern: "diag_{YYYY}{MM}{DD}_{HH}{mm}{ss}.nc"
  frequency_steps: 1
```

`native_example_diag` is 42 on every cell and includes the metadata registered
by the scheme. `native_example_multiplier` is registered and omitted by the
publication filter.

---

## `cece_data`

Configuration for data streams that read external emission inventories and auxiliary fields via AMIO (Asynchronous Multidimensional I/O) with AXIS regridding.

### Stream Properties

| Key | Type | Description |
| --- | --- | --- |
| `name` | String | Unique identifier for the data stream |
| `file` | String | Path to the NetCDF data file. May contain date tokens (`%y4`, `%m2`, `%d2`, `%h2`, `%n2`) for inventories split by date; see [Date tokens in file names](#date-tokens-in-file-names). |
| `refresh_interval_seconds` | Integer | (Optional) Data ingestion interval in seconds. Must be a positive multiple of `timestep_seconds`. Default: `0` (use `timestep_seconds`, i.e., ingest every step). |
| `cadence` | String | (Optional) How file records are addressed: `series` (default), `daily`, `monthly`, `hourly`, `weekly`, or `stepwise`. See [Record Selection](#record-selection-cadence). |
| `kind` | String | (Optional) Data stream kind: `grid` (default) or `point` (in development). Gridded data uses spatial regridding. Point data ignores regridding. |
| `format` | String | (Optional) Required if `kind` is `point`. Specifies the format of the point stream. Currently supported: `point_nc` (see [Point Stack Format](point_stack_format.md)), and `volcano_rc` (in development). |
| `time_var` | String | (Optional) Name of the time coordinate variable. Default: `time` (falls back to `Time`, `t`, `valid_time`). |
| `time_units` | String | (Optional) Override for the time variable's CF `units` attribute (e.g. `"hours since 2020-01-01 00:00:00"`). Use when the file's attribute is missing or non-standard. |
| `calendar` | String | (Optional) Override for the time variable's CF `calendar` attribute: `gregorian`/`standard`/`proleptic_gregorian`, `noleap`/`365_day`, or `360_day`. |
| `yearFirst` | Integer | First calendar year of data coverage in the file. Default: `0`. Only consulted on the arithmetic fallback path (`daily`/`monthly` cadence with an undecodable time axis). |
| `yearLast` | Integer | Last calendar year of data coverage in the file. Default: `0`. Same applicability as `yearFirst`. |
| `yearAlign` | Integer | Simulation year corresponding to the first file year. Default: `0` (no shift, simulation years map 1-to-1 onto file years). |
| `taxmode` | String | Behavior when the simulation time falls outside coverage: `cycle` (default, clamp to the closest covered year), `extend` (hold the nearest end), or `limit` (fail). |
| `tintalgo` | String | Temporal interpolation: `linear` or `nearest`. Default: `nearest`. Ignored by the `stepwise` cadence. |
| `time_label` | String | (Optional) Where each time coordinate sits in the interval its record describes: `auto` (default), `start`, `center`, or `end`. Applies to decoded time axes. See [Time Labels](#time-labels-time_label). |
| `mapalgo` | String | Spatial regridding: `consd` (default), `bilinear`, `bicubic`, `nn`/`nearest`, or `passthrough`. First-order conservative methods normalize every weight by the destination cell area (`consd` semantics), so for a regional source domain with partially filled destination cells the global integral is preserved. `consf` (source-area normalization) and `redist` (decomposition redistribution) are not implemented and are rejected during method resolution. `passthrough` requires identical dimensions and ordered source/target coordinates, then copies without AXIS regridding. Sample methods use center coordinates; bilinear and bicubic require structured source stencils. Conservative methods require usable cell boundaries with compatible declared geometry models. For `kind: point`, the default and only permitted value is `passthrough`; point ingestion remains in development. |
| `input_gridspec_file` | String | Optional source geometry file for this stream. `gridspec_file` is accepted as an alias; if both are set, they must match. This is separate from `driver.gridspec_file`, which describes the destination grid. For `kind: point`, omit it or use an empty string. |
| `longitude_variable`, `latitude_variable` | String | Optional explicit source center coordinate variable names. When absent, CECE detects coordinates from supported conventional names. |
| `geometry_reconstruction` | String | Optional source boundary policy. Exact values: `none` (default), `rectilinear_midpoint`, `gaussian_latlon` (named `F<N>` target grids use their AXIS mesh directly; arbitrary center-only grids still need Gaussian weights/bounds), or `curvilinear_approximate` (not trusted for conservative remapping). See [policy assumptions](mesh_file_input.md#geometry-reconstruction-policies). |
| `data_model` | String | (Optional) AMIO NetCDF data model for reads: `enhanced`, `classic`, or `auto`. Default behavior is auto (`enhanced` first, then `classic` fallback on backend open failure). |
| `use_local_time` | Boolean | (Optional) With `cadence: weekly` and `tintalgo: nearest` only: each cell reads the weekly record of its **local** weekday instead of the UTC weekday. Requires `local_time.enabled` and a 7-record file. Default: `false`. See [Local-weekday weekly profiles](#local-weekday-weekly-profiles-use_local_time). |
| `variables` | List | (Optional) Variable mappings between file and model. If omitted, null, or empty, the stream `name` is used for both names and the standalone driver logs a warning. A mapping may be a string shorthand or a map with a required `model` name and optional `file` name; omitted `file` defaults to `model`. |

### Variable Mapping

| Key | Type | Description |
| --- | --- | --- |
| `file` | String | Variable name in NetCDF file |
| `model` | String | Internal field name in CECE |
| `levels` | Integer | (Optional) Number of nonspatial layers for this variable. Defaults to the global model `nz`; values must be positive. |

For canonical BDSNP, add a stream under `cece_data.streams`. The two
biome-dependent fields use 24 layers, while scalar fields omit `levels`:

<!-- cece-validate: context cece_data.streams -->
```yaml
- name: soilnox_inputs
  file: soilnox.nc
  variables:
    - file: SOILNOX_LAND_FRACTIONS
      model: soilnox_land_fractions
      levels: 24
    - file: SOILNOX_CANOPY_NOX
      model: soilnox_canopy_nox
      levels: 24
```

**Example:**
```yaml
cece_data:
  streams:
    - name: "MACCITY_CO"
      file: "/data/inventories/MACCity_CO_2000-2010.nc"
      # cadence omitted -> "series": the file's own time axis is decoded and the
      # simulation time is bracketed against the actual record times.
      taxmode: "cycle"          # Outside 2000-2010, read the closest covered year
      tintalgo: "linear"        # Linear interpolation between bracketing records
      mapalgo: "consd"          # Conservative regridding
      variables:
        - file: "MACCity_CO"    # Variable name in file
          model: "global_co_inventory"  # Internal CECE field name

    - name: "HTAP_NOX"
      file: "/data/inventories/HTAPv3_NOx_*.nc"  # Wildcard for multiple files
      yearAlign: 2020           # Simulation year 2020 aligns to the first file year
      taxmode: "extend"         # Clamp to the nearest end outside the covered range
      tintalgo: "linear"
      mapalgo: "consd"
      data_model: "classic"     # Force classic model for legacy files
      variables:
        - file: "NOx_TOTAL"
          model: "regional_nox_override"

    - name: "DIURNAL_PROFILE"
      file: "/data/profiles/diurnal_nox.nc"
      cadence: "hourly"         # Profile: select record by hour-of-day (0-23)
      mapalgo: "consd"
      variables:
        - file: "NOx_HOURLY"
          model: "nox_diurnal_scale"

    - name: "MONTHLY_CLIM"
      file: "/data/climatology/monthly_co.nc"
      cadence: "monthly"        # Series with a monthly arithmetic fallback
      tintalgo: "linear"        # Mid-month linear interpolation
      mapalgo: "consd"
      variables:
        - file: "CO_MONTHLY"
          model: "co_monthly_clim"
```

### Record Selection (`cadence`)

`cadence` selects *how* a stream's file records are addressed for a given simulation
date-time. There are three kinds:

| `cadence` | Kind | Behavior |
| --- | --- | --- |
| *(omitted)*, `series` | Series | Decode the file's CF time axis and bracket the simulation time against the actual record times. Honors `tintalgo`, `taxmode`, and `yearAlign`. |
| `daily`, `monthly` | Series | Same as `series`, but if the time axis cannot be decoded, degrade to calendar arithmetic at the stated granularity (day-of-year / month-of-year) using `yearFirst`, `yearLast`, `yearAlign`, and `taxmode`. |
| `hourly`, `weekly` | Profile | Climatological profile indexed directly by a calendar field: hour-of-day (records 0–23) or day-of-week (records 0–6, 0 = Monday). The time axis is not read. `tintalgo` is honored; `taxmode`, `yearAlign`, `yearFirst`, and `yearLast` are ignored (a warning is logged if set). |
| `stepwise` (alias `step`) | Stepwise | Opt-in step-index cycling: record `= step_index % n_records`. Time is ignored entirely. `tintalgo`, `taxmode`, and `yearAlign` are ignored (a warning is logged if set). |

Any other value is a configuration error.

> **Changed behavior:** omitting `cadence` used to mean step-index cycling. It now
> means `series` (time-aware record selection), which is almost always what is
> wanted. Set `cadence: stepwise` to opt back in to the old index-walking behavior.

#### Date tokens in file names

Set a stream's `file` to one path pattern for an inventory split by date. This
works in both the standalone driver and coupled NUOPC runs. CECE fills
`%y4`, `%m2`, `%d2`, `%h2`, and `%n2` with the zero-padded simulation year,
month, day, hour, and minute, respectively. The finest token defines the
file period. For example:

```yaml
cece_data:
  streams:
    - name: "SO2"
      file: "/data/qfed/qfed2.emis_so2.006.%y4%m2%d2.nc4"
      tintalgo: "linear"
```

For series records with a readable CF time axis, the stream behaves as if the
existing files were concatenated into one: CECE opens the adjacent period's
file when needed to bracket the simulation time. It also opens it, if it
exists, where a record's interval edge (`nearest`) or center (`linear`) at the
end of the existing files had to be guessed from the spacing inside them, so
the neighbor's stamp can settle it. With `start` and `end` labels, a file's
last (or first) record is centered halfway to the next (or previous) file's
stamp, so with `linear` a file with a single such record may need both
neighbors open at once. The files must share
the same source grid, and their time axes must have compatible calendars and
non-overlapping, ascending records. `tintalgo`, `taxmode` (default `cycle`),
and `time_label` mean the same as for a fixed file name, so replacing a fixed
file name with a pattern that expands to it gives the same results.

The file for the simulation period must exist; CECE does not search for
substitute dates. When an adjacent file is missing but the existing files can
still serve the time, the guess stands in for it and nothing is reported:

* With `nearest`, the time must lie within the existing files' record
  intervals (see [Time Labels](#time-labels-time_label)).
* With `linear`, it must lie between the existing files' first and last record
  centers, since interpolation never extrapolates.

So under `taxmode: limit`, a run needs exactly the files whose records cover
it in that sense. Otherwise the missing file is needed: under `taxmode: limit`
the run fails, naming it. Under `extend` or `cycle`, CECE warns once and uses
the files that exist; when the time falls outside them, the current file is
used alone under the stream's `taxmode`, exactly as if that file had been
named directly.

With `nearest`, a file holding a single record gets an interval from its joined
neighbors, or else only from CF bounds under `time_label: auto`. Without one, it
resolves to its record whatever the `taxmode`, as a fixed single-record file
does. Nonzero
`yearFirst`/`yearLast`/`yearAlign`, lists of patterns, and globs are not
supported for date-templated streams.

#### Local-weekday weekly profiles (`use_local_time`)

A `weekly` stream normally reads one record for the whole globe, chosen by the UTC
weekday. For gridded day-of-week factors such as CAMS-TEMPO, each cell should instead use
the factor of its own local weekday. Set `use_local_time: true` on the stream:

```yaml
local_time:
  enabled: true

cece_data:
  streams:
    - name: "CAMS_WEEKLY"
      file: "/data/profiles/weekly_factors.nc"   # exactly 7 records, 0=Monday
      cadence: "weekly"
      use_local_time: true
```

- It is supported only with `cadence: weekly` and `tintalgo: nearest` (the default), and
  the file must have exactly 7 records. Other combinations are configuration errors, as is
  enabling it while `local_time.enabled` is false.
- UTC offsets span -12 h to +14 h, so a cell's local date is the UTC date or the day before
  or after it. Every rank reads and regrids those three records, and each cell takes the
  one for its local weekday. A record is read once per week, as in the UTC case.
- The composed field changes whenever a cell's local date changes, so it is recomputed
  every time the stream is ingested. Keep `refresh_interval_seconds` at one hour or less
  (quarter-hour zones such as Nepal flip up to one refresh interval late).
- Only the day of week is localized. An `hourly` stream is still indexed by the UTC hour.
- The same offset grid and caveats apply as for the layer option; see
  [`local_time`](#local_time).

#### Decoding the time axis

For `series` (and the `daily`/`monthly` variants) the driver reads the stream's time
coordinate variable — `time_var`, defaulting to `time` with fallbacks to `Time`, `t`,
and `valid_time` — together with its CF `units` (`"<unit> since <reference>"`) and
`calendar` attributes. Only fixed-length units are decodable: seconds, minutes, hours,
and days. Months and years are calendar-ambiguous and are treated as undecodable.

Use `time_units` and `calendar` to supply these values for files whose attributes are
missing or non-standard; the config values take precedence over the file's attributes.

If the axis cannot be decoded and the cadence carries no granularity to fall back on
(that is, plain `series` on a file with more than one record), the run fails with a
message pointing at the three ways out: set `time_units`, use `cadence: daily`/`monthly`,
or use `cadence: stepwise` to ignore time altogether. A file with a decodable single
record resolves to record 0, except under `taxmode: limit`. There, `tintalgo: nearest`
rejects times outside the record's interval when CF bounds give it under
`time_label: auto`, and `tintalgo: linear` rejects any time but the record's center
(the midpoint of its bounds under `auto`, otherwise its stamp) because it cannot
extrapolate.

#### Numeric types and packed data

Variables and coordinates are read using the element type the file declares, so
integer-valued time axes, coordinates, and data (all common in CF files) decode
correctly. CF packing attributes are applied on read wherever they are present:

$$\mathrm{value} = \mathrm{stored} \times \mathrm{scale\\_factor} + \mathrm{add\\_offset}$$

This needs no configuration — `scale_factor` and `add_offset` are picked up from the
file, and a variable without them is read unchanged.

#### Interpolation

`tintalgo: nearest` (the default) reads the record whose interval contains the
simulation time (see [Time Labels](#time-labels-time_label)); for evenly spaced records
this is the closest record. `tintalgo: linear`
reads the two bracketing records and blends them on the source grid before regridding.
On the arithmetic fallback path, `monthly` uses the mid-month convention and `daily`
uses the mid-day convention, so e.g. January 1 blends the December and January records.

The `hourly` and `weekly` profiles interpolate cyclically about each record's midpoint,
so Sunday 18:00 blends the Sunday and Monday records a quarter of the way across.

#### Time Labels (`time_label`)

A record's time coordinate may sit at the start, the middle, or the end of the interval it
describes, and CF files rarely state which. `time_label` names the convention so the
driver brackets against interval centers rather than the raw stamps:

| `time_label` | Meaning |
| --- | --- |
| `auto` (default) | Use the axis's CF `bounds` when it has them; otherwise infer from a monthly axis, where stamps that all fall on the first day of a month at 00:00 are read as `start` and stamps that all fall on a month's last day as `end`, or from a day-spaced axis, where stamps that all fall at 00:00 are read as `start` and stamps that all fall at 12:00 are already centers. Every other axis is left as `center`, with a warning. |
| `start` | Each stamp opens the interval it labels. |
| `center` | Each stamp is the middle of its interval, which reaches halfway to the neighboring stamps. Also suits instantaneous snapshots, each standing for the time nearest it. |
| `end` | Each stamp closes the interval it labels. A monthly stamp of `2020-02-01T00:00` is the exclusive end of January; one on another day, such as `2020-01-31`, labels its whole month. |

If the time variable advertises a CF `bounds` attribute, `auto` takes each record's
interval straight from the bounds variable and infers nothing. An explicit `time_label`
overrides the bounds as a manual escape hatch.

Without bounds, `auto` only infers from monthly and daily axes, where the stamps
themselves give the convention away. A daily axis cannot tell `start` from `end` — both
land at midnight — so midnight stamps are assumed to be `start`, the far more common
convention for daily means and scale factors. The driver logs that assumption once per
axis; set `time_label: end` for a right-labelled daily file, or `time_label: center` if
each stamp is the middle of its interval. Sub-daily axes are left as `center`, also with
a warning. Nothing is inferred there because a stamp on the hour is equally consistent
with an interval start and with an interval middle, and because a run whose timestep
matches the record spacing lands on the stamps themselves, where both readings select
the same record.

`start` and `end` apply to any decoded axis. The opposite bound is the neighbouring
record, so an hourly-mean file stamped on the hour brackets against half-hour centers.
Monthly axes use calendar arithmetic instead, since month lengths vary. A stamp on the
last day of a month labels the whole month under `end`, with its center halfway between
the two month boundaries. For non-monthly axes, the end intervals mirror the spacing of
the nearest pair of stamps.

Every record therefore covers an interval. `tintalgo: nearest` reads the record whose
interval contains the simulation time, and `linear` interpolates between interval
centers. Without labels, a file stamping December data `2020-12-01` would send a
December 20 simulation time to the January record. A file holding a single record is
the exception: one stamp shows no spacing (not even that the axis is monthly), so its
interval is known only from CF bounds under `time_label: auto`. An explicit
`time_label` overrides the bounds and leaves it without one.

### Temporal Alignment Semantics (`yearAlign`, `taxmode`)

`yearAlign` shifts the simulation time onto the file's time axis: it names the
simulation year that corresponds to the file's **first** year. `yearAlign: 0` (the
default) means no shift — simulation years map 1-to-1 onto file years. On the
arithmetic fallback path the dataset year is computed as:

$$\mathrm{effective\\_year} = \mathrm{yearFirst} + (\mathrm{sim\\_year} - \mathrm{yearAlign})$$

`taxmode` decides what happens when the simulation time falls outside the file's
coverage:

* **`cycle`** (default): for a file whose records span whole calendar years, clamp the
  simulation year to the closest year the file covers, keeping the month-by-month
  seasonality of that year. A 2000–2023 inventory reads its 2023 records for simulation
  year 2026, and a single-year climatology reads its one year every simulation year. A
  sub-annual axis carries no year structure, so it wraps by the axis period instead: a
  48-record hourly file repeats every 48 hours and simulation hour 53 reads record 5.
* **`extend`**: clamp to the nearest end of the file's coverage. Useful for running past
  the last year of an inventory.
* **`limit`**: no record is resolved and the run fails. With `tintalgo: nearest` the file
  covers its records' whole intervals (see [Time Labels](#time-labels-time_label)). For
  example, a day-spaced file stamped at 00:00 without CF bounds, which `auto` reads as
  `start`, covers each day from 00:00 to 24:00, so a run needs exactly the days it spans.
  A single record without an interval resolves at any time.
  `tintalgo: linear` cannot extrapolate, so it needs the time between the first and last
  record centers, and a single record covers only its center.

`yearFirst` and `yearLast` describe the file's year coverage. They are only consulted on
the arithmetic fallback path; when the time axis is decodable the record times carry that
information themselves, so setting them on a `series` stream logs a warning.

### Practical Applications & Common Use Cases

#### 1. Future Projections / Present-Day Runs with Historical Inventories
**Scenario:** You are running a simulation for year 2026, but your emissions inventory (e.g., CEDS or HTAP) only extends through 2023. You want all simulation years $\ge 2023$ to use the 2023 emission rates.
```yaml
cece_data:
  streams:
    - name: "CEDS_ANTHRO_NOX"
      file: "/data/emissions/CEDS_NOx_2000-2023.nc"
      cadence: "monthly"
      taxmode: "extend"         # Sim year 2026 clamps to the last file record
      tintalgo: "linear"
      # yearFirst/yearLast only matter if the time axis cannot be decoded:
      yearFirst: 2000
      yearLast: 2023
```

#### 2. Historical Reanalysis / Hindcast Runs
**Scenario:** You are running a historical simulation (e.g., 2010–2015) using a multi-year dataset that covers 2000–2020. Each simulation year should strictly use the corresponding file year.
```yaml
cece_data:
  streams:
    - name: "HISTORICAL_EMISSIONS"
      file: "/data/emissions/inventory_2000-2020.nc"
      cadence: "monthly"
      yearAlign: 0              # 1-to-1 mapping (sim year 2015 -> file year 2015)
      taxmode: "limit"          # Fail if the simulation leaves 2000-2020
      tintalgo: "linear"
```

#### 3. Holding a Multi-Year Inventory's Seasonal Cycle
**Scenario:** You have a 10-year dataset (2000–2010) and are simulating 2011–2030. Later simulation years should keep the file's seasonal cycle rather than freezing on its final record.
```yaml
cece_data:
  streams:
    - name: "CYCLING_INVENTORY"
      file: "/data/emissions/inventory_2000-2010.nc"
      cadence: "monthly"
      taxmode: "cycle"          # Sim years after 2010 read the 2010 records, month by month
      tintalgo: "linear"
```
Where `extend` would hold the single last record (December 2010) for the rest of the run,
`cycle` clamps only the year, so each simulation month still reads that month's record.

#### 4. Applying a Single-Year Inventory to a Different Simulation Year
**Scenario:** You have a single-year inventory for year 2010, but you are running a simulation for year 2020.
```yaml
cece_data:
  streams:
    - name: "SINGLE_YEAR_INVENTORY"
      file: "/data/emissions/inventory_2010.nc"
      cadence: "monthly"
      yearAlign: 2020           # Sim year 2020 aligns to the first file year (2010)
      taxmode: "extend"
      tintalgo: "linear"
```

#### 5. Monthly Climatologies (12-Record Files)
**Scenario:** You have a 12-month climatology file (Jan–Dec) that applies identically to every simulation year.
```yaml
cece_data:
  streams:
    - name: "MONTHLY_CLIMATOLOGY"
      file: "/data/climatology/monthly_isoprene.nc"
      cadence: "monthly"        # Falls back to month-of-year indexing if the
                                # 12-record axis has no decodable units
      tintalgo: "linear"        # Smooth mid-month interpolation
      taxmode: "cycle"          # Reuse the same 12 records every year
```

#### 6. Daily Climatologies and Daily Emissions Files
**Scenario:** Reading daily data files (e.g., 365/366-day daily climatology or multi-year daily emissions).
```yaml
cece_data:
  streams:
    - name: "DAILY_CLIMATOLOGY"
      file: "/data/climatology/daily_emissions.nc"
      cadence: "daily"          # Falls back to day-of-year indexing (records 0-364/365)
      tintalgo: "linear"        # Smooth intra-day linear interpolation
      taxmode: "cycle"

    - name: "MULTIYEAR_DAILY_EMISSIONS"
      file: "/data/emissions/daily_inventory_2000-2023.nc"
      cadence: "daily"
      taxmode: "extend"
      tintalgo: "linear"
      yearFirst: 2000           # Fallback-path coverage hints
      yearLast: 2023
```

#### 7. Diurnal (Hourly) and Weekly Variation Profiles
**Scenario:** Applying 24-hour diurnal scale factors or 7-day weekly scale factors. These
are climatological profiles, not time series, so the file's time axis is not consulted and
no other temporal keys apply.
```yaml
cece_data:
  streams:
    - name: "DIURNAL_SCALE"
      file: "/data/profiles/diurnal_factors.nc"
      cadence: "hourly"         # Selects record 0-23 by hour of day

    - name: "WEEKLY_SCALE"
      file: "/data/profiles/weekly_factors.nc"
      cadence: "weekly"         # Selects record 0-6 by day of week (0=Mon ... 6=Sun)
```

#### 8. Sub-Daily Time Series (e.g. Hourly Emissions over a Date Range)
**Scenario:** An hourly emissions file spanning several days. This is a *series*, not an
hour-of-day profile — each record has its own date, so `cadence: hourly` would be wrong.
```yaml
cece_data:
  streams:
    - name: "HOURLY_FIRE_EMISSIONS"
      file: "/data/emissions/fire_hourly_20240701-20240707.nc"
      # cadence omitted -> series: bracket the simulation time on the decoded axis
      tintalgo: "linear"
      taxmode: "extend"         # Hold the last record once the run outlasts the file
```

#### 9. Ignoring Time Entirely (Legacy Step Cycling)
**Scenario:** Reproducing the pre-`series` default, where record `n` is read on step `n`
regardless of the simulation date.
```yaml
cece_data:
  streams:
    - name: "STEP_CYCLED_INPUT"
      file: "/data/inventories/records.nc"
      cadence: "stepwise"       # record = step_index % n_records; time is ignored
```

#### 10. Files with Missing or Non-Standard Time Metadata
**Scenario:** A file whose time variable is named `valid_time` and carries no `units`
attribute, so the axis cannot be decoded from the file alone.
```yaml
cece_data:
  streams:
    - name: "LEGACY_INVENTORY"
      file: "/data/inventories/legacy_no_units.nc"
      time_var: "valid_time"
      time_units: "hours since 2020-01-01 00:00:00"
      calendar: "noleap"
      tintalgo: "linear"
```

---

## `output`

Configuration for NetCDF output file generation with emission fields.

| Key | Type | Description |
| --- | --- | --- |
| `enabled` | Boolean | Enable NetCDF output. Presence of the `output:` block enables output unless `enabled: false`; with no block, output is disabled. `enabled: false` keeps the rest of the block as dormant configuration. |
| `directory` | String | Output directory path |
| `filename_pattern` | String | Filename template with time substitution |
| `frequency_steps` | Integer | Output frequency in timesteps |
| `include_diagnostics` | Boolean | (Optional) Master opt-in for publishing scheme diagnostics, on both channels: the NetCDF file channel (which additionally requires `enabled: true`) and the NUOPC coupled export channel. Default `false`, which leaves the `diagnostics:` block dormant and the output unchanged. See [`diagnostics`](#diagnostics). |
| `fields` | List | Fields to write; each entry is either a field name string or a map with `name` and optional `attributes` |
| `amio_worker_threads` | Integer | (Optional) Number of AMIO background I/O worker threads for output. Must be ≥ 1 when explicitly set; nonpositive values are rejected. When omitted, falls back to `driver.amio_worker_threads`. |
| `amio_staging_buffer_count` | Integer | Number of output staging buffers, in `[1, 4096]`. Default: `2`. The writer waits for each asynchronous write and bounds the pool at this count. |
| `amio_staging_buffer_capacity_bytes` | Integer | Minimum capacity of each output staging buffer, in `[1, 1073741824]`. Default: `67108864` (64 MiB). The writer automatically raises this to fit one complete `float64` output field. |
| `amio_staging_timeout_ms` | Integer | Output staging acquisition and write-completion timeout, in `[1, 60000]` milliseconds. Default: `60000`. |
| `global_attributes` | Map | (Optional) Map of NetCDF global attribute names to string, number, or boolean values, overriding any defaults. |

### Fields and Attributes

Each `fields` entry selects a field to write and optionally carries the
NetCDF attributes written on that variable. A plain string is shorthand for
a field with no configured attributes; the map form pairs the required
`name` with an optional flat `attributes` map (attribute name → value).

```yaml
output:
  fields:
    - name: co
      attributes:
        units: "kg m-2 s-1"
        long_name: "carbon_monoxide_emission_flux"
    - nox                        # shorthand: written with no configured attributes
    - name: isoprene
      attributes:
        units: "kg m-2 s-1"
        long_name: "isoprene_emission_flux"
        coordinates: "lat lon"
```

Semantics:

- Only configured attributes are emitted. A field without an `attributes`
  map gets no attributes — the writer never fabricates `units` or
  `long_name`.
- The `coordinates` attribute is the one exception: it defaults to
  the written field shape (`"time lev lat lon"`) for every field, and can be
  overridden per field via `attributes`.
- The coordinate variables `lon`, `lat`, `lev`, and `time` carry fixed
  built-in attributes and are not affected by `attributes`.
- `units`, `short_name`, and `long_name` are currently optional; they will
  eventually be required on every output field, sourced from a
  field-metadata dictionary with the inline `attributes` map acting as the
  per-config override layer.

### Custom Global Attributes

The optional `global_attributes` map allows you to override recognized global NetCDF attributes on the output files:

```yaml
output:
  global_attributes:
    title: "My Custom MPAS Emission Simulation Run"
    institution: "National Center for Atmospheric Research (NCAR)"
    references: "Custom project publication URL (2026)"
```

The standalone writer automatically populates a standard set of geoscientific default attributes (`title`, `Conventions`, `institution`, `source`, `history`, `references`, `comment`, and `gridspec_file`). Values supplied for attributes recognized by AMIO override these defaults; unrecognized keys are ignored by AMIO, and the writer logs a warning for each one. AMIO writes any value that parses as a number, quoted or not, as a numeric NetCDF attribute.

### Filename Pattern Substitutions

| Token | Description |
| ----- | ----------- |
| `{YYYY}` | 4-digit year |
| `{MM}` | 2-digit month |
| `{DD}` | 2-digit day |
| `{HH}` | 2-digit hour |
| `{mm}` | 2-digit minute |
| `{ss}` | 2-digit second |

**Example:**
```yaml
output:
  enabled: true
  directory: "./output"
  filename_pattern: "cece_emissions_{YYYY}{MM}{DD}_{HH}{mm}{ss}.nc"
  frequency_steps: 1            # Output every timestep
  amio_worker_threads: 2
  amio_staging_buffer_count: 2
  amio_staging_buffer_capacity_bytes: 67108864
  amio_staging_timeout_ms: 60000
  fields:
    - name: "co"
      attributes:
        units: "kg m-2 s-1"
        long_name: "carbon_monoxide_emission_flux"
    - name: "nox"
      attributes:
        units: "kg m-2 s-1"
        long_name: "nitrogen_oxides_emission_flux"
    - "isoprene"
    - "sea_salt_total"
```

---

## `nuopc`

The optional top-level `nuopc:` section declares which fields CECE exchanges
with a coupling framework when it runs through the NUOPC cap
(`cece_nuopc_app`). It has no effect on the standalone C++ driver, and when
the section is absent (or empty) the cap advertises no fields at all — the
standalone behavior of the cap is then byte-for-byte unchanged.

```yaml
species:                  # the export key 'oc' must be a species here
  oc:
    - field: OC_ANTHRO
      operation: add
meteorology:              # the import key 'temperature' must be an input here
  temperature: air_temperature
nuopc:
  export_fields:          # optional; keys must be species in `species:`
    oc:
      standard_name: "agent_count_emission_flux_of_particulate_organic_matter"
      units: "kg m-2 s-1"    # optional; must match the dictionary's canonical units
      name: "oc_flux"        # optional state item name; defaults to the species key
  import_fields:          # optional; keys must be input names in
                         # `meteorology:`, `scale_factors:`, or `masks:`
    temperature:
      standard_name: "air_temperature"
      units: "K"
      name: "tmp"           # optional; defaults to the input key
```

### Entry properties

| Key | Required | Notes |
| --- | -------- | ----- |
| `export_fields.<species>` | — | one entry per emission species to expose to a coupled host; the exported field is the species' aggregated emission flux |
| `import_fields.<input>` | — | one entry per host-provided forcing input; the key must exist in `meteorology:`, `scale_factors:`, or `masks:` so the delivered values can be resolved to a model input name |
| `standard_name` | yes | the NUOPC community standard name for the field; validated against the active NUOPC Field Dictionary when the cap advertises |
| `units` | no | must equal the dictionary's canonical units for that standard name; omitted means the dictionary's canonical units apply |
| `name` | no | the name of the field in the coupling state; defaults to the species key (exports) or input key (imports). Must not contain `/` |

### Field geometry

The exchange geometry is fixed and not user-configurable:

- **Exports** are rank-3 fields: the two horizontal grid dimensions plus a
  vertical dimension spanning `1:nz`, where `nz` comes from
  `driver.grid.nz`.
- **Imports** are rank-2 surface fields (the two horizontal grid dimensions,
  no vertical).

### Dictionary membership is a host responsibility

The `standard_name` values are checked against the NUOPC Field Dictionary at
runtime, when the cap advertises its fields — not when the configuration is
parsed. The ESMF library ships with a small preloaded dictionary covering
common ocean and land-surface names only; emission and other specialized names
must be provided by the **host application** that drives the coupling, which
installs its dictionary before any component initializes. If a name is not in
the active dictionary, the run fails loudly at advertise time and the error
message names the offending standard name.

When running the NUOPC cap standalone for testing, the app accepts a
`--field-dictionary <path.yaml>` flag to emulate a host that provides a
community dictionary:

```bash
./bin/cece_nuopc_app --field-dictionary tests/nuopc_coupling/test_field_dictionary.yaml \
    examples/cece_config_ceds_oc_small_coupled.yaml
```

Without the flag, the preloaded dictionary is used, so a config advertising
names outside it fails at advertise — the expected behavior for a host that
has not supplied the needed entries.

### Validation at parse time

The configuration parser rejects, with an error naming the offending key:

- an export key that is not a configured emission species;
- an import key that appears in none of `meteorology:`, `scale_factors:`, or
  `masks:`;
- an entry with a missing or empty `standard_name`;
- a `standard_name` or `name` containing `/`;
- unknown sub-keys under an entry.

### Coupled behavior in one paragraph

At initialization the cap advertises every configured export and import, and
the coupling framework connects matching pairs between components. Connected
exports are reference-shared: a host that realizes on CECE's grid reads
CECE's computed emission storage directly, with no per-step copy. Connected
imports are realized on the geometry the host provides, and each step the cap
copies the delivered values into the simulation's input fields before the
compute step. Fields that are configured but never connected are removed at
realization, allocate nothing, and produce no error — which is what keeps a
`nuopc:`-bearing config byte-for-byte identical to the same run without
peers. See [NUOPC Cap Parity](nuopc_cap_parity.md) for the data-flow walk and
the coupling integration tests.

A complete example lives in
`examples/cece_config_ceds_oc_small_coupled.yaml` (the small CEDS ocean
fixture plus a `nuopc:` block exporting `oc` and importing one temperature
field).
