# Python data sources

`DatasetSource` accepts a caller-supplied xarray Dataset. `MonetioSource`
uses `monetio.load(source, files=..., **reader_options)` from the MONETIO v1
revision recorded as `monetio_v1_commit` in
[compatibility-lock.json](../../tests/data/interfaces/compatibility-lock.json).
MONETIO and its reader-specific dependencies are optional; the adapter imports
it when opened.

EarthAccess streaming is separate from these providers: `cece.stream_bridge`
resolves NASA Earthdata collections and injects fields into a simulation
import state at a requested time, rather than serving `read(time, selection)`
calls to a `Model`. Use `cece.sources` for model-attached providers and the
stream bridge for configured native simulations fed by EarthAccess data.

```python
from cece.sources import DatasetSource

source = DatasetSource(dataset, variables=['forcing'], tolerance='30min')
with model:
    model.add_source(source, mapping={'forcing': 'base_anthropogenic_nox'},
                     selection={'member': 0})
    result = model.step(time='2020-01-01T00:00:00Z', dt=3600)
```

A custom provider can implement `open()`, `read(time, selection)` returning a
mapping of labeled fields, and `close()`. A model owns attached providers and
closes them. Each destination field has one owner; an attached source cannot
replace an explicitly set input. Restart serialization with attached providers
is currently unsupported. Restarting a source-driven run requires the caller to
reconstruct its model and forcing explicitly.

Time selection is nearest with an explicit tolerance. Ensemble members and
recognized forecast cycle and lead dimensions require explicit selection.
Forecast lead coordinates must be resolved into a valid-time axis and removed
before using `DatasetSource`: the pinned MONETIO NCEP reader can discard a
separate `valid_time` coordinate when a `time` coordinate is present.
Inputs must already have the model's dimensions, coordinates, and units; there
is no implicit regridding or retrieval-to-emission conversion. For two-dimensional
rectilinear fields, `cece.preparation.regrid_rectilinear` explicitly uses the
AXIS Python package from HELM; it currently supports only
passthrough and nearest-neighbor methods, with finite unmasked fields and full
target coverage. GFS, GEFS and
satellite readers can be requested through MONETIO. An offline synthetic
grouped TEMPO fixture exercises MONETIO's quality screening, bounded time
selection, and rejection of its swath by CECE's rectilinear regridder. Real
product files, other reader formats, forecast conventions, swath regridding,
and coverage have not yet been validated by this adapter. Prepare such data explicitly and
check geometry and provenance before supplying it to a model.

The GFS and GEFS readers are also exercised offline using MONETIO's NCEP GRIB
sample. Its scalar `validDate` is checked against the requested time and
tolerance; `leadTime` without a valid date is rejected. This fixture is not an
ensemble-member product, so GEFS member selection still needs real-product
validation.

Install the optional AXIS Python package from the pinned HELM checkout with
`python -m pip install ./extern/helm/libs/axis`. The package and its compiled
engine have their own build dependencies.

For a single column, `cece.preparation.sample_point` selects the nearest
rectilinear source center on a sphere. Supply an explicit maximum distance in
kilometers; the returned field records the selected center and distance. This
operation does not perform conservative interpolation or swath processing.

When a dataset's `time` coordinate is known to represent forecast initialization
and `step` is a selected scalar timedelta, construct valid times explicitly:

```python
from cece.preparation import forecast_valid_time
from cece.sources import DatasetSource

prepared = forecast_valid_time(forecast)
source = DatasetSource(prepared, variables=['forcing'], tolerance='30min')
```

The helper retains initialization times as `forecast_reference_time`. Do not use
it if the reader's `time` already represents valid time or if the meaning of the
coordinate is uncertain. Multiple leads must be selected and prepared separately.
