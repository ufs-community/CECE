# Fire emissions: product support and limits

The prepared bulk-product path supports local RAVE v2r0 and GBBEPx v4r0/v5r0 inputs: decoders validate source metadata, preparation writes normalized interval files, and the prepared runtime verifies manifests, source hashes, cutoffs, profile identities, and conservative spatial/temporal allocation. Existing fire-free runtime behavior is unchanged. This is not a production chemistry certification or an operational Ursa recipe.

The product decoder and preparation support are distinct from chemistry approval. The CB6 factor rows are verified against the pinned upstream excerpt and confirmed by the user, but the asset registry still marks CB6 production use false: redistribution permission is unverified and independent target budgets remain pending. Passing parser or sample-conservation tests does not remove that gate. RAVE FRP/FRE diagnostics are retained as diagnostics; they do not activate an FRP-to-emissions conversion.

This fire scheme does not implement plume rise: it exports surface fluxes and leaves vertical placement to the configured vertical distribution or host. Plume-rise support is separate from this product-ingestion pathway.

## RAVE derivation references

The proposed derivation profile is `rave-atbd-2.1-unscaled`; it is not yet implemented. The [RAVE ATBD v2.1](https://www.ospo.noaa.gov/resources/documents/pdf/RAVE_ATBD.pdf) describes 10-minute FRP reconstruction and hourly integration, even though its diurnal climatologies are built in five-minute bins. The earlier [Li et al. (2022)](https://repository.library.noaa.gov/view/noaa/67902/noaa_67902_DS1.pdf) study describes five-minute reconstruction, different long-gap burn durations and sensor-pair timing, and eight species rather than eleven. They are not interchangeable profiles. The ATBD's eleven-row factor table has an eight-species caption, so deployed coefficients still require verification.

Both references describe five vegetation groups derived from 2019 MODIS land cover and North American EPA Level I ecoregions. The user selected VIIRS AST IGBP17 as a land-cover substitute, not an established equivalent: its crosswalk, aggregation and compatibility with the reconstruction assets must be validated. AST's surface-type climatology is not a fire-radiative-power diurnal climatology or an ecoregion map; compatible FRP/burn-duration tables and ecoregions are still needed. The [RAVE manifest](../data/fire/rave_atbd_2_1_manifest.yaml) records document hashes, differences and remaining gates. No raw-sensor RAVE or GBBEPx derivation is enabled by these references.

The standalone VIIRS IGBP17-to-RAVE biome crosswalk maps classes 1-5 to forest, 6-7 to shrubland, 8-9 to savanna, 10-11 to grassland and 12/14 to cropland. It rejects fill, water and classes without a documented five-biome mapping rather than treating them as zero fire. It is not connected to input preparation or runtime, and its aggregation and compatibility with deployed RAVE climatology remain unverified. In the inspected VIIRS file, 0 is fill and 17 is water; a 20-class dataset must not be interpreted as IGBP17. The separate experimental three-component product splitter treats class 17 as water: it assigns no biome component when all selected species have zero mass and rejects positive emissions over water. Its remaining class assignments, AST ingestion and source-grid alignment are not validated for production.

Four Phase 3 demonstration configurations are generated from the factor manifest by [`scripts/generate_fire_cb6_examples.py`](../scripts/generate_fire_cb6_examples.py):

The generated YAML files are checked in for direct use and review; the generator keeps their shared species, factors, and asset hashes consistent. Run `python scripts/generate_fire_cb6_examples.py --check` to verify they match.

| Product | Native product species (direct, non-CB6-speciated) | CO/PM2.5 factor profile |
|---|---|---|
| Hourly RAVE | [`cece_config_fire_rave_cb6_native.yaml`](../examples/cece_config_fire_rave_cb6_native.yaml) | [`cece_config_fire_rave_cb6_speciation.yaml`](../examples/cece_config_fire_rave_cb6_speciation.yaml) |
| Daily GBBEPx | [`cece_config_fire_gbbepx_cb6_native.yaml`](../examples/cece_config_fire_gbbepx_cb6_native.yaml) | [`cece_config_fire_gbbepx_cb6_speciation.yaml`](../examples/cece_config_fire_gbbepx_cb6_speciation.yaml) |

The native profile passes selected product fields through unchanged and excludes PM25, TPM, NOX and VOC. The factor profile requests only CO and PM25, maps them with the 43 manifest coefficients, and excludes all other product species. Choose one profile/configuration per run; do not combine their outputs. The native outputs retain product-species names and are not CB6 mechanism-ready. The factor outputs are exact mass-basis factor targets; they are not a complete or production-certified CB6 mechanism. Redistribution rights, independent budgets and deployed-mechanism compatibility remain unresolved.

The native CB6 and proposed GOCART-2G examples also request separate `FIRE_NATIVE_*` diagnostics: RAVE provides PM25, TPM, NOX and VOC; GBBEPx v4r0 and v5r0 provide PM25 and NOX. These fields are remapped product mass fluxes, not CB6 or GOCART-2G species. The NOx reference basis and VOC composition are unverified. PM25 and TPM overlap each other and OC/BC-derived fields; never add them to each other or to mapped emissions. The diagnostics are nonproduction and must not be used as mechanism emissions.

The optional `native_diagnostic_species` list is supported only with prepared bulk-product input. It must contain unique PM25, TPM, NOX or VOC entries separate from `requested_species`. Missing product fields are errors. These diagnostics bypass chemistry mapping and retain an explicit diagnostic-only identity through allocation; they do not supply a NOx basis, VOC composition, or a particulate-overlap profile for chemistry.

All four configs use a 72x46 CONUS grid, `nz: 1`, surface placement and explicit `kg m-2 s-1` exports. The physical longitude extent is -125 to -66 degrees, represented as 235 to 294 degrees to match the products' 0-to-360 longitude coordinates. They select source-resolved allocation, fixed UTC cutoffs and unscaled inputs. Runtime target-cell areas use AXIS's great-circle edge convention; RAVE curvilinear source areas use the same polygon method, while GBBEPx source areas retain the regular 0.1-degree product bounds.

## Preparing and running GBBEPx and RAVE

The workflow is: local product files -> source manifest -> preflight -> normalized interval files and manifest -> CECE driver. The following commands run from the repository root and use existing gridded emissions products, not raw satellite observations.

### 1. Build CECE

Configure CECE as described in the [developer quick start](developer_guide.md#quick-start). Python 3.10 or later and PyYAML are also required.

```bash
cmake --build build --target cece_fire_product_normalize cece_standalone_driver
export CECE_FIRE_PRODUCT_NORMALIZER=build/cece_fire_product_normalize
```

Substitute your build directory if it is not named `build`.

### 2. Obtain and hash the product files

Place the sample files at the locations referenced by the example source manifests. The [product sample manifest](../data/fire/product_samples_manifest.yaml) records their sources and expected hashes. Check the files with:

```bash
sha256sum \
  data/fire/product_samples/GBBEPx-all01GRID_v4r0_20230224_sample.nc \
  data/fire/product_samples/RAVE-HrlyEmiss-13km_v2r0_20260701_sample.nc
```

Expected SHA256 values:

```text
GBBEPx  4dbcff118dd4bf78013d69a260c4700225464f1c0c3301839eb62d74ba40b56c
RAVE    0ac99097022d50bd9128af93df8268a3d53f96b70bad8d267cfde497ab264141
```

For different product files, calculate their hashes instead of reusing these.

### 3. Create or update source manifests

Use the [GBBEPx source manifest](../examples/fire_sources/gbbepx_v4r0.yaml) and [RAVE source manifest](../examples/fire_sources/rave_v2r0.yaml) as templates. For each source interval, provide a unique `source_id`, adapter and product versions, variant, interval start and end, acquisition and availability timestamps, `local_path`, and the input file's `content_sha256`. Relative `local_path` values are resolved relative to the source manifest.

The default per-source `fill_policy` is `unavailable`: cells filled across all mass species retain zero coverage and cannot form a complete inventory. The supplied example manifests explicitly use `fill_policy: assume_zero`: for RAVE v2r0 this treats an all-species `-1` fill as zero emissions; for GBBEPx v4r0/v5r0 it treats an all-species `0` fill as zero emissions. This is an **assumption**, not evidence that observation coverage is complete. It can hide genuinely unavailable data; use it only when appropriate for the source and application. Other fill values remain unavailable, and inconsistent species fill masks are rejected. The selected policy is recorded in the prepared interval manifest and NetCDF metadata. Changing the source manifest requires re-preparation; inspect existing outputs before using `--overwrite`.

GBBEPx uses `gbbepx-v4r0` or `gbbepx-v5r0` and daily intervals; RAVE uses `rave-v2r0` and hourly intervals. For V5, set both product and algorithm versions to `v5r0`. The declarations must agree with the files. Normalization currently requires local files; preparation does not download remote products.

For NOAA files named like `GBBEPx-all01GRID_v5r0_blend_sYYYYMMDDHHMMSS0_eYYYYMMDDHHMMSS0_cYYYYMMDDHHMMSS0.nc` or the equivalent RAVE product, generate a source manifest instead of editing each entry manually. For example, from the repository root:

```bash
python scripts/generate_fire_source_manifest.py \
  --input_source gbbepx_v5 \
  --input_path /path/to/gbbepx \
  --start 202606300000 \
  --end 202607030000 \
  --output /path/to/gbbepx_v5_sources.yaml
```

Replace the paths with your input directory and desired manifest location; the output directory must already exist. Supported adapters are `gbbepx-v4r0`, `gbbepx-v5r0`, and `rave-v2r0` (`gbbepx_v4` and `gbbepx_v5` are aliases). Times are UTC in `YYYYMMDDHHMM` format, with an inclusive start and exclusive end. GBBEPx timestamps must be at midnight and RAVE timestamps on the hour; the range must contain whole daily or hourly intervals. Alternatively, replace `--start` and `--end` with `--time_range` followed by one or more individual timestamps. Exactly one matching file must exist for each timestamp directly in the input directory. The script hashes each file and writes absolute `local_path` values; update them if the files move. It sets both `acquired_at` and `available_at` to the filename's creation time and derives the interval end from the product cadence. Verify these declarations against the actual product metadata and availability before preflight. The output is a source manifest, not a complete CECE driver configuration. Generated source manifests omit `fill_policy` and therefore use the strict default; explicitly add `fill_policy: assume_zero` to each appropriate source only after evaluating the assumption above.

### 4. Configure the CECE run

Start with one of the native or factor configurations for each product in the table above. For your data, adjust the driver dates, timestep and target grid; `source_manifest`; `input_manifest`; output directory; and fixed `availability_cutoff`. Sources must cover the requested intervals and be acquired and available by the applicable cutoff. CECE driver clock values use `YYYY-MM-DDTHH:MM:SS` without a timezone suffix; preparation interprets them as UTC. Product, source-manifest and cutoff timestamps use UTC with a trailing `Z`.

The preparation `--output-dir` must contain the `manifest.yaml` named by the configuration's `input_manifest`. The supplied native and factor examples for each product share a prepared manifest; choose one configuration per run and do not add their outputs together.

### 5. Preflight

```bash
python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_rave_cb6_speciation.yaml \
  --output-dir examples/fire_inputs/rave --preflight-only

python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_gbbepx_cb6_speciation.yaml \
  --output-dir examples/fire_inputs/gbbepx --preflight-only
```

Preflight checks configuration, source hashes and selection policies without creating normalized files or running CECE. Decoder checks against actual product metadata happen during normalization.

### 6. Normalize

```bash
python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_rave_cb6_speciation.yaml \
  --output-dir examples/fire_inputs/rave

python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_gbbepx_cb6_speciation.yaml \
  --output-dir examples/fire_inputs/gbbepx
```

Each output directory receives `manifest.yaml` and an `intervals/` directory containing normalized NetCDF files. These prepared outputs are not included in the repository: generate them before running any of the example configurations, including the GOCART-2G examples. Preparation computes the generated hashes automatically. If an existing manifest is incompatible, inspect the change and use `--overwrite` when replacement is intended.

### 7. Understand and verify the SHA256 values

| Field | What is hashed | How it is supplied or checked |
|---|---|---|
| Source manifest `sources[].content_sha256` | Original product NetCDF file bytes | Calculate it when creating the source manifest; preparation verifies it. |
| Prepared manifest `sources[].content_sha256` | The same original product file | Preparation records it. |
| Prepared manifest `intervals[].source_content_sha256` | The same original product file | Preparation records it as interval provenance. |
| Prepared manifest `intervals[].content_sha256` | Generated normalized interval NetCDF file bytes | Preparation calculates it; runtime verifies the file. |
| Prepared manifest `intervals[].grid_sha256` | Serialized grid identity and geometry, not a file | The decoder calculates it. |
| Prepared manifest `source_manifest_sha256` | Exact bytes of the input source-manifest YAML | Preparation calculates it; even YAML formatting changes can change it. |

The grid identity includes the grid ID, coordinate system, longitude convention, selected window, coordinates, bounds and cell areas. The interval filename includes the first 12 characters of the hash of the source ID string and the first 12 characters of the normalized file hash; the manifest records the full file hashes.

For example, verify the source manifests and generated interval files with:

```bash
sha256sum examples/fire_sources/gbbepx_v4r0.yaml
sha256sum examples/fire_inputs/gbbepx/intervals/*.nc

sha256sum examples/fire_sources/rave_v2r0.yaml
sha256sum examples/fire_inputs/rave/intervals/*.nc
```

Compare the results with the corresponding fields in each generated `manifest.yaml`, matching interval files by their `path`. Older interval files may also remain in the directory after replacement.

Other hashes appear with additional options. `cutoff_schedule_sha256` hashes the schedule file; a product-time profile's `content_sha256` hashes its profile file. Scaling and component profiles can carry separate identity hashes; for RAVE's embedded scaled variant, the scaling identity uses the source-file hash. Profile assets may also have their own pinned file hashes. These are distinct from the interval and source hashes. The examples above use fixed cutoffs, source-resolved timing and unscaled inputs.

### 8. Run the driver

For example, run the native configuration for each product:

```bash
./build/cece_standalone_driver examples/cece_config_fire_rave_cb6_native.yaml
./build/cece_standalone_driver examples/cece_config_fire_gbbepx_cb6_native.yaml
```

Alternatively, run either product's factor configuration against its prepared manifest:

```bash
./build/cece_standalone_driver examples/cece_config_fire_rave_cb6_speciation.yaml
./build/cece_standalone_driver examples/cece_config_fire_gbbepx_cb6_speciation.yaml
```

Outputs are written to the selected configuration's `output.directory`, with fluxes in `kg m-2 s-1`. The chemistry and diagnostic limitations above apply. GBBEPx lacks source CH4, TPM and VOC; requesting an unavailable source species is an error.

## Longer tests: three days per product

The same workflow applies to longer periods. The following example runs the products **separately**: GBBEPx from 2023-02-24 through 2023-02-26, and RAVE from 2026-07-01 through 2026-07-03. Both end times are exclusive. Obtain the additional actual product files first; the one-interval examples above do not provide all the files needed for these three-day runs.

1. **Collect and hash the files.** Use three GBBEPx daily files covering
   `[2023-02-24T00:00:00Z, 2023-02-27T00:00:00Z)` and 72 RAVE hourly files
   covering `[2026-07-01T00:00:00Z, 2026-07-04T00:00:00Z)`. Calculate a
   separate hash for each file, substituting your actual directories:

   ```bash
   sha256sum /path/to/gbbepx/*.nc
   sha256sum /path/to/rave/*.nc
   ```

   A hash identifies the exact file bytes, not its date. Different files need
   not have different hashes if their bytes are identical.

2. **Create separate source manifests and configurations.** From the
   repository root, copy the existing examples to new files so the original
   examples remain unchanged:

   ```bash
   mkdir -p fire_3day
   cp examples/fire_sources/gbbepx_v4r0.yaml fire_3day/gbbepx_sources.yaml
   cp examples/fire_sources/rave_v2r0.yaml fire_3day/rave_sources.yaml
   cp examples/cece_config_fire_gbbepx_cb6_native.yaml fire_3day/gbbepx_config.yaml
   cp examples/cece_config_fire_rave_cb6_native.yaml fire_3day/rave_config.yaml
   ```

   Edit each source manifest's `sources` list to contain one entry per file:
   three GBBEPx entries or 72 RAVE entries. Copy the respective template
   entry, then set a unique `source_id`, actual `local_path`, file-specific
   `content_sha256`, interval bounds, and actual `acquired_at` and
   `available_at` values for every file. Keep the matching product, adapter,
   version, variant and chemistry declarations. Paths are absolute or relative
   to the new source manifest's directory; the copied example's relative path
   must therefore be updated. Do not invent acquisition times or reuse a hash
   for a different file. For files with the supported NOAA filenames, the
   generator in step 3 above can create each source manifest instead.

   Intervals must cover the run period without gaps or overlapping selected
   intervals. Include only sources overlapping the requested model period:
   preflight rejects a selected source outside it. Each manifest is for its
   own product, not a mixture of GBBEPx and RAVE.

3. **Configure each run.** In `fire_3day/gbbepx_config.yaml`, set:

   ```yaml
   driver:
     start_time: '2023-02-24T00:00:00'
     end_time: '2023-02-27T00:00:00'
     timestep_seconds: 86400
   ```

   In `fire_3day/rave_config.yaml`, set:

   ```yaml
   driver:
     start_time: '2026-07-01T00:00:00'
     end_time: '2026-07-04T00:00:00'
     timestep_seconds: 3600
   ```

   These are partial snippets: retain the copied `driver.grid` and the rest of
   each configuration. Set the fire options `source_manifest` to
   `fire_3day/gbbepx_sources.yaml` or `fire_3day/rave_sources.yaml`, and
   `input_manifest` to `fire_3day/gbbepx_inputs/manifest.yaml` or
   `fire_3day/rave_inputs/manifest.yaml`, respectively. Set separate
   `output.directory` values as well.

   Choose a fixed UTC `availability_cutoff` at or after the actual acquisition
   and availability times of every selected source. For a test with
   different cutoffs per model interval, use the supported `host_supplied`
   cutoff schedule instead. Retain the matching adapter and
   `product_time_allocation: source_resolved` from each copied example.

4. **Preflight and normalize.** Build and set
   `CECE_FIRE_PRODUCT_NORMALIZER` as in step 1 above. Then run:

   ```bash
   python scripts/prepare_fire_inputs.py \
     --config fire_3day/gbbepx_config.yaml \
     --output-dir fire_3day/gbbepx_inputs --preflight-only
   python scripts/prepare_fire_inputs.py \
     --config fire_3day/rave_config.yaml \
     --output-dir fire_3day/rave_inputs --preflight-only

   python scripts/prepare_fire_inputs.py \
     --config fire_3day/gbbepx_config.yaml \
     --output-dir fire_3day/gbbepx_inputs
   python scripts/prepare_fire_inputs.py \
     --config fire_3day/rave_config.yaml \
     --output-dir fire_3day/rave_inputs
   ```

   Preparation verifies each input hash and creates one normalized interval
   file per selected source. Each prepared manifest records the individual
   source and normalized-file hashes, plus one `source_manifest_sha256` for
   the complete source YAML. `grid_sha256` may be shared by intervals with the
   same decoded grid identity and geometry; it is not a combined emissions
   hash.

5. **Run and check outputs.**

   ```bash
   ./build/cece_standalone_driver fire_3day/gbbepx_config.yaml
   ./build/cece_standalone_driver fire_3day/rave_config.yaml
   ```

   CECE checks the relevant normalized files and requires complete temporal
   coverage for every requested model interval. It does not reopen the
   original product files during prepared runtime. Inspect the configured
   output directories for the three daily or 72 hourly outputs.

If a source file changes, recalculate its hash and update its manifest entry before preparing again. Adding or editing entries also changes the hash of the entire source manifest. Use `--overwrite` when intentionally replacing an incompatible prepared manifest; older normalized files may remain on disk, but the current manifest identifies the files used by the run.

## Proposed GOCART-2G product examples

The nonproduction [GOCART-2G profile](../data/fire/ufschem_gocart2g_profile.yaml) uses the proposed BC 80/20 and OC 50/50 splits and passes SO2 and NH3 through. It excludes PM2.5 and TPM to avoid adding overlapping particulate pools. The OC-to-BRC mass basis, factors, tracer definitions, rights and independent budgets have not been verified against a deployed UFS-Chem mechanism. These examples are not operational or production-certified.

The following configurations use existing gridded product emissions, not FRP-derived emissions. They require the full local files and hashes identified in the [product sample manifest](../data/fire/product_samples_manifest.yaml); the GBBEPx sample is approximately 526 MB. Configurations: [RAVE](../examples/cece_config_fire_rave_gocart2g.yaml) and [GBBEPx](../examples/cece_config_fire_gbbepx_gocart2g.yaml). From the repository root:

```bash
cmake --build build --target cece_fire_product_normalize cece_standalone_driver
export CECE_FIRE_PRODUCT_NORMALIZER=build/cece_fire_product_normalize
python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_rave_gocart2g.yaml \
  --output-dir examples/fire_inputs/rave_gocart2g
python scripts/prepare_fire_inputs.py \
  --config examples/cece_config_fire_gbbepx_gocart2g.yaml \
  --output-dir examples/fire_inputs/gbbepx_gocart2g
./build/cece_standalone_driver examples/cece_config_fire_rave_gocart2g.yaml
./build/cece_standalone_driver examples/cece_config_fire_gbbepx_gocart2g.yaml
```

Each outputs six mapped surface fluxes and the available separate native diagnostics in `kg m-2 s-1` on the same demonstration grid as the CB6 examples. The prepared manifests have target identities and must be regenerated for these configurations, rather than reusing the CB6 manifests. These are standalone demonstrations, not FV3 tile or CATChem host output. GOCART-2G and AM4.1 are distinct target mappings; neither is a processing stage of the other. The GOCART-2G profile identity and example paths have been renamed; update existing configurations and regenerate their prepared inputs before using the renamed examples.

The proposed AM4.1 mapping is not runnable: preparation does not yet attach verified source-grid biome identities or a verified NOx reference basis, and the bulk inventory currently loses the product identity needed to enforce product-specific coefficients. The mapper can combine direct CO with composition-specific outputs only under independent-coefficient semantics, with distinct targets and matching component identities; this has synthetic tests but does not supply the missing product metadata. Do not substitute one product's coefficients for the other or invent missing GBBEPx CH4/VOC. See [tasks](../specs/001-fire-emissions/tasks.md) for the remaining implementation and certification gates.

| Product | Revision and sample | Interval and units | Species support |
|---|---|---|---|
| RAVE | v2r0; 2026-07-01 actual sample and 24 hourly crops in [`tests/data/fire/product_samples/`](../tests/data/fire/product_samples/) | Hourly; normalized to kg/cell/interval | All 11 canonical species; unscaled and embedded scaled variants |
| GBBEPx | v4r0; 2023-02-24 actual sample and crops in [`tests/data/fire/product_samples/`](../tests/data/fire/product_samples/) | Daily; source flux kg m-2 s-1 integrated over cell area and 86400 seconds | Eight species: CO2, CO, BC, OC, PM2.5, SO2, NH3, NOx; CH4, TPM and VOC unavailable |
| GBBEPx | v5r0; user-supplied 2026-06-30 sample | Daily; source flux kg m-2 s-1 integrated over cell area and 86400 seconds | Same eight emission species as V4; CH4, TPM and VOC unavailable |

RAVE and GBBEPx V4 source hashes and independent crop/reference totals are recorded in [`data/fire/product_samples_manifest.yaml`](../data/fire/product_samples_manifest.yaml) and [`tests/data/fire/product_samples/manifest.yaml`](../tests/data/fire/product_samples/manifest.yaml). Requesting a missing GBBEPx species is an error, not an implicit zero. The default decoder preserves all-species fill as unavailable. The explicit `assume_zero` policy for the documented product sentinels is described above; it cannot distinguish no-fire cells from missing coverage.

[`data/fire/cb6_fire_factors_manifest.yaml`](../data/fire/cb6_fire_factors_manifest.yaml) records 17 PM2.5-referenced and 26 CO-referenced CB6r5-AE7-AQ rows and their source identity. PM2.5 coefficients sum to 1.0; CO coefficients sum to 1.1247. Those are observed sums, not normalization instructions. The source excerpt is [`data/fire/cb6_fire_config.txt`](../data/fire/cb6_fire_config.txt); its asset hash and unresolved redistribution rights are recorded in [`data/fire/asset_registry.yaml`](../data/fire/asset_registry.yaml). These factors are not a complete production-ready CB6 fire profile: rights, independent gas/aerosol budgets and compatibility with the production target mechanism must be resolved first.

Exports are extensive target-species mass divided by target cell area and the exact model interval, in `kg m-2 s-1`. Declare every `FIRE_` export in `output.fields` and/or `nuopc.export_fields` with those units. Fire exports are surface fields; existing species vertical-distribution configuration (`vdist`) remains responsible for placement in model levels. Select `unscaled` or RAVE's embedded `scaled` variant at decode time. CECE rejects repeated scaling and does not apply extra fire scaling during preparation. FRP, FRE and dry-matter diagnostics do not replace product species mass.

## Implemented contracts

[The shared input API](../include/cece/cece_fire_input.hpp) currently provides:

- Validated UTC timestamps, positive half-open intervals, independent
  source/product/algorithm/delivery identities and explicit availability cutoffs.
  Timestamps use `YYYY-MM-DDTHH:MM:SSZ` and Gregorian years 0001-9999;
  leap seconds, invalid dates and implicit/local time zones are rejected.
- Immutable shared grid definitions with explicit degree coordinates, quadrilateral
  corner bounds, positive supplied areas in m2 and a longitude convention.
  The initial supported CRSs are `EPSG:4326` and `OGC:CRS84`; projected coordinates
  require a future validated adapter. Date-line crossing and polar bounds are
  retained, not used to invent replacement cell areas.
- Component-resolved, selected-species inventory masses in kg, source/profile
  identities when supplied, coverage and quality. Product inventories may mark
  components unprofiled for invariant mappings; composition-specific mappings
  require matching identities, and FRP-derived inputs require biome/composition
  metadata. Species totals are calculated from those components.
- Product intervals with explicit availability for all eleven canonical species,
  source-grid cell areas, quality/coverage, and normalized kg/cell/interval
  masses. Supported source units are `kg/cell/interval`, `kg s-1`, and
  `kg m-2 s-1`; rates and fluxes are integrated over the exact UTC interval
  and source-cell areas. Overlapping intervals for the same product are rejected.
- Target-specific products retain their target id/version and kg fields and
  bypass bulk mapping only on an exact target match. Optional FRP, FRE, and dry
  matter diagnostics do not replace product mass or trigger emissions derivation;
  scaling identities are retained and a second scaling application is rejected.
- Explicit NOx reference mass and VOC profiles when those species are selected.
  A particulate-overlap profile is required when selected PM25/TPM total pools
  coexist with each other or with OC/BC component pools; no combined total of
  overlapping pools is exposed. Optional FRE/dry-matter diagnostics remain absent
  unless supplied.

These in-memory contracts are used by the decoders, normalized writer and prepared-product runtime. Scientific-profile verification and production eligibility remain separate approval gates. Unsupported metadata, missing composition for a composition-specific mapping, nonfinite/negative mass and unavailable input cannot silently become valid zero-emission inventories. Partial positive coverage is retained explicitly and not renormalized into emissions.

## Fire option validation

The native parser exposes typed `PhysicsSchemeConfig.fire` options when the scheme name is `fire`. Python uses the existing `PhysicsSchemeConfig(name="fire", options={...})` representation and validates the same option combinations. No defaults are inserted into the Python options dictionary, preserving serialization.

Both reject unknown keys and require an explicit mode, provider, target revision and cutoff policy. `prepared` requires `input_manifest`; `coupled` prohibits that prepared-file reference. Optional `source_manifest` is exclusively a preparation input, must differ from the prepared output (including symlink aliases), and is not required merely to parse a prepared runtime configuration. Paths retain the existing working-directory-relative convention.

- Product mode requires `product_adapter` and `product_time_allocation`
  (`uniform`, `source_resolved` or `profile`). Only `profile` accepts and requires
  `product_time_profile`. Scientific derivation profiles are prohibited.
- Derivation requires `scientific_profile`, positive
  `max_observation_age_seconds`, and bulk chemistry; product options are prohibited.
- `chemistry_state` defaults to `bulk`, requiring `fire_mapping_file`.
  `target_specific` is product-only and prohibits a second mapping file.
  `mechanism_file`, `target_id` and `target_version` are always required.
- `requested_species` defaults to all eleven canonical bulk identifiers;
  explicit lists must be nonempty, unique and canonical.
- `cutoff_mode: fixed` requires `availability_cutoff` in strict UTC and prohibits
  `cutoff_schedule`. `host_supplied` prohibits a fixed timestamp and requires a
  schedule path for prepared inputs; a coupled host may optionally provide a
  matching schedule.
- `missing_policy: reconstruct` requires a named `reconstruction_policy`,
  positive `max_gap_seconds` and positive `max_observation_age_seconds`.
  The default `error` policy prohibits reconstruction options.
  Integer bounds are 1-2147483647 seconds.
- `scaling` defaults to `none`. Mapping dictionaries require nonempty strings;
  explicit output aliases must be unique.

Only one fire contribution is accepted per configuration: the current contract does not identify independent spatial supports sufficiently to prove multiple contributions nonoverlapping. This prevents accidental duplicate fire mass.

The option parser checks declarations only; the prepared runtime separately verifies normalized interval content, manifest/file identity, temporal-profile identity and cutoff consistency. Successful parsing does not certify a scientific profile. The [configuration validation CLI](../scripts/validate_cece_config.py) reuses the Python checks and recognizes the registered `fire` scheme. The prepared adapter supports bulk products only; coupled ingestion and target-specific product loading are not implemented.

## Source-manifest preflight

[`prepare_fire_inputs.py`](../scripts/prepare_fire_inputs.py) can validate a product-mode source manifest before any normalized output directory exists. It reuses the Python CECE configuration validator, verifies local file SHA256 values, checks declared acquisition/availability cutoffs and source priorities, and validates configured cutoff schedules and temporal-profile compatibility. Preflight does not contact remote URIs or download sample granules.

Run it with `--preflight-only` to check metadata without creating output. The non-preflight path requires the built normalizer executable. It supports local bulk RAVE v2r0 and GBBEPx v4r0/v5r0 inputs, validates source-manifest declarations against product metadata, preserves source intervals, and writes one normalized NetCDF file per source interval. Files are staged and checksummed before the manifest is atomically committed; failures remove newly committed intervals and preserve any previous manifest and files. Each interval file keeps the decoded source identity and delivery ID separate from its source-manifest ID. Remote acquisition and target-specific products are not supported. The prepared runtime consumes the normalized manifest, but still requires a compatible mapping profile and a supported rectilinear CECE target grid. Component biome/composition identities are required only by composition-specific mappings; the Phase 3 invariant product examples do not require them. FRP derivation still requires its applicable biome/composition identities. This does not imply chemistry certification.

Product and prepared-interval NetCDF reads, normalized-product writes, and byte streams for fire profiles and checksums use rank-local AMIO I/O. YAML is parsed by CONF from the same bytes used for its digest. Hosts that initialize the core directly must register a target-profile loader before initializing a bulk fire scheme; the driver provides `RegisterFireProfileLoader()`. Coupled hosts can instead register their own loader via `RegisterFireTargetProfileLoader()`.

Build the writer and run preparation with:

```bash
cmake --build build-fire --target cece_fire_product_normalize
CECE_FIRE_PRODUCT_NORMALIZER=build-fire/cece_fire_product_normalize \
  python scripts/prepare_fire_inputs.py \
    --config path/to/product-config.yaml \
    --output-dir fire_inputs/product
```

The configured source manifest must use adapter IDs `rave-v2r0`, `gbbepx-v4r0` or `gbbepx-v5r0`, explicit local file hashes, product/algorithm versions, source variant, source interval, acquisition and availability timestamps. Both supported GBBEPx revisions advertise only their eight available species; the normalized manifest records unavailable species explicitly. V5 parsing support validates the supplied daily gridded-emissions format; it does not implement or certify V5's upstream FRP-to-emissions method.

## Synthetic mapping scheme

`FireScheme` accepts a validated bulk inventory through its staging API, applies the hash-pinned target profile and required-species list, sums mapped component masses, and exports each configured `FIRE_` field as kg m-2 s-1 over the inventory's exact interval and cell areas. Exact-target inputs can bypass bulk mapping only when their target id and version exactly match the configured target. The scheme rejects missing staged intervals, missing/wrong-sized output fields, non-mass output units and invalid mass/area values rather than creating zero-filled outputs.

The scheme boundary and runtime lifecycle are covered with explicitly synthetic, non-production chemistry assets. The prepared adapter loads normalized product intervals, allocates them to the model interval/grid, and hands the resulting component-resolved inventory to `FireScheme::Run`. Coupled provider loading and host-field bindings remain unsupported. The shared driver registers the prepared adapter before core initialization. Applications using the core lifecycle directly must link `cece_driver` and call `cece::RegisterPreparedFireRuntimeAdapter()` from `cece/cece_fire_io.hpp` before initializing a prepared fire scheme.

Typed target profiles default to `mapping_factor_semantics: partition`, which requires explicit unit-sum factors. The nonproduction `independent_coefficients` mode preserves non-normalized coefficients such as the CB6 CO rows; it does not certify target budgets or permit production activation. It permits invariant and composition-specific mappings for the same source only when their target names are distinct. Required composition identities must still match for every component. For partition profiles, mass-basis mappings are checked against the configured absolute and relative tolerances per component and source species, after any OC-to-OM conversion. Molar-equivalent NOx output is converted to the input reference mass for this check. Independent coefficients and sources with non-mass mappings are not subject to this mass-partition check.

## Bounded provider foundation

[FireIntervalProvider](../include/cece/cece_fire_input.hpp) accepts already decoded bulk inventories through prepared-file and coupled-byte staging methods. Both verify `identity.content_sha256` against the supplied normalized payload using OpenSSL SHA256. Files are read in 64 KiB chunks and checked on every staging attempt, including reuse of an unchanged filename. Prepared staging does not reopen raw sources. The RAVE/GBBEPx decoders and source-preparation path verify raw local assets at their acquisition boundary.

The window has explicit positive limits for slots, cells, components and encoded metadata per interval. They bound retained logical data independently of run length, not process RSS or allocations made by a caller before staging. Each slot holds at most one inventory. A failed stage throws, records a bounded rejection reason and leaves no ready or zero-filled payload. A ready interval may be revised before consumption, but cannot be silently evicted or replaced with different time support. Overlapping ready intervals are rejected.

Cache identities include run/revision, mode, interval/grid/content and accepted source hashes, acquisition/availability/cutoff, quality/science/scaling/target profile identities, raw selection/schedule hashes and product temporal policy and profile. Accepted-source ordering is canonicalized. Missing or incompatible profile/cutoff declarations fail; profile hashes are identity references, not proof of scientific certification.

Callers borrow a ready interval, successfully commit its output, then consume the expected cache identity and evict/reuse its slot. Consumption releases the inventory and advances constant-size committed-end/cutoff watermarks. Replayed or overlapping committed support, stale cache identities, out-of-order commits and backward cutoffs fail. Persist the provider checkpoint with output and restore the same run/revision on restart; historical reprocessing requires an explicit new run/revision. Durable output/checkpoint atomicity and measured high-resolution memory behavior are not established. This provider foundation is distinct from prepared-product runtime loading.

## Conservative allocation foundation

The shared allocation helper works on one explicit source interval and a supplied first-order AXIS operator. It intersects positive half-open UTC intervals, allocates mass uniformly within that source interval, converts each source component/species from extensive kg to density using source area, applies AXIS, then recovers extensive target kg. `DstArea` and `FracArea` normalization are handled separately; fraction-normalized densities are multiplied by target coverage when recovering mass. Source/target physical areas must match the operator's area metric up to one common scale, such as spherical area to m2.

The helper validates nonnegative weights, indices, areas, source support and destination normalization before use. It retains each source component's composition identity through allocation and returns per-component/per-species and species-total kg budgets. Supported source and allocated target budgets must agree within 1e-6 relative plus 1e-12 absolute tolerance. There is no sum across overlapping particulate species. Accepted source hashes and NOx/VOC/particulate conventions are retained. Optional FRE and dry matter are allocated by the same extensive-quantity operator with separate MJ and kg budgets; absent diagnostics remain absent rather than being inferred from product mass.

Space/time coverage is reported without renormalizing missing support. Inventory mass already represents supported mass, so coverage is not multiplied into mass again. Unmapped or temporally disjoint cells remain unavailable, not valid-zero fire. Observed/reconstructed/valid-zero quality remains explicit. This primitive is applied independently to retained source intervals by the prepared adapter, which then combines component-preserving results over the model interval and regenerates conservative weights for each source/target geometry. This does not certify target chemistry or replace a validated source composition.

## Fixtures and scientific gates

[The asset registry](../data/fire/asset_registry.yaml) distinguishes pinned product references, verified-but-not-production CB6 factors, synthetic test data and blocked scientific prerequisites. ABI/VIIRS reference scenes, compatible RAVE derivation/ancillary assets and production-ready fire profiles for supported chemistry targets remain unavailable. No MEGAN factor is used as a fire factor.

[The RAVE ATBD manifest](../data/fire/rave_atbd_2_1_manifest.yaml) pins the inspected NOAA document and records unresolved cloud-threshold and table-caption inconsistencies. [The FRP reference manifest](../tests/data/fire/frp_reference_manifest.yaml) records the missing independent sensor scenes and preapproved tolerances. Neither manifest installs or certifies a derivation profile.

The candidate NOAA vegetation file's bounded header identifies a 2020 VIIRS 17-class IGBP product, with class 17 water; it does not establish compatibility with RAVE's described 2019 MODIS ancillary, verified grid alignment, or redistribution rights. The synthetic product splitter accepts class-17 water only when every selected species has zero mass; otherwise it raises an error. Missing or invalid classes are rejected even for zero-fire cells. No ancillary loader or production biome mapping is implied by these synthetic tests. The RAVE reference manifest also records a candidate CC-BY-4.0 reprocessed output archive; paired sensor inputs and approved tolerances remain missing.

The [GBBEPx V5 evidence manifest](../data/fire/gbbepx_v5_atbd_manifest.yaml) records a distinct algorithm: available ATBD excerpts describe direct VIIRS FRP-to-emissions estimates calibrated to QFED, not the RAVE FRE-to-dry-matter chain. The decoder accepts supplied V5 daily gridded emissions using the verified sample's V4-like dimensions, species names and flux units; this is file-format support only. The complete V5 ATBD and coefficients have not been verified, and supplied product emissions continue to bypass all FRP-to-emissions conversion. NOAA's linked VIIRS I-band active-fire ATBD documents an upstream sensor product; it is not the V5 emissions ATBD.

An experimental swath-area helper estimates spherical pixel areas from local geolocation-center differences and excludes explicitly marked deleted pixels. This is not a certified VIIRS footprint or conservative cell-overlap method, and is not connected to a raw-input adapter or a runtime derivation profile. Cloud-covered land still requires a separately validated land/water mask.

[The constant-power fixture](../tests/data/fire/synthetic_interval.yaml) contains deliberately artificial coefficients and hand-derived expectations. Its content digest is recorded in the registry. It must not be used in production.

The [ATBD forest illustration](../tests/data/fire/rave_atbd_forest_reference.yaml) uses hypothetical already-corrected sensor values and transcribed ATBD forest means to check the stated precedence and dimensional arithmetic. It is not a test of CECE sensor fusion or derivation, a deployed-table verification, or a production profile. Document and derived-table redistribution rights remain unverified; the fixture records the conservative no-permission status.

The native fire selectors and Python configuration tests exercise fixture consistency, option/input validation, typed profile loading/mapping, registered-scheme mass-flux export, exact-target bypass and test-helper device round trips. Product tests decode pinned RAVE/GBBEPx crops and all 24 RAVE hours. Conservation tests include actual RAVE and GBBEPx sample mass allocated over multiple model substeps and changing target geometry, alongside interval subdivision, extensive/density equivalence, partial support, mixed components and generated AXIS weights across global longitude conventions and polar rows. The product crops and 24-hour series are not distributed in the repository. Stage the files listed in the [fixture manifest](../tests/data/fire/product_samples/manifest.yaml), including the `rave-24h` subdirectory, and set `CECE_FIRE_TEST_DATA` to that directory to run the real-product tests. Without staged files those tests report skips; when the variable is set, missing fixtures are errors. No public staging location is currently configured. The [shared option cases](../tests/data/fire/config_cases.yaml) exercise native and Python acceptance; neither suite loads production scientific assets. Passing these checks does not certify NOAA science, chemical mapping, coupled parity, offline operation or high-resolution memory behavior.
