"""Python lifecycle for the shared standalone and NUOPC simulation facade."""

from __future__ import annotations

import math
from collections.abc import Mapping
from datetime import datetime, timezone
from pathlib import Path

import numpy as np
import yaml

from . import _cece_core
from .exceptions import CeceConfigError
from .grid import Grid
from .model import _seconds

_UNIT_ALIASES = {
    "dimensionless": "1",
    "none": "1",
    "m/s": "m s-1",
    "W/m2": "W m-2",
    "kg/m2/s": "kg m-2 s-1",
}


def _species_import_fields(config):
    fields = set()
    for layers in config.get("species", {}).values():
        for layer in layers or []:
            if not isinstance(layer, Mapping):
                continue
            if layer.get("field"):
                fields.add(layer["field"])
            fields.update(layer.get("scale_fields") or [])
            fields.update(layer.get("masks") or [])
    return fields


def _stream_import_fields(config):
    fields = set()
    for stream in (config.get("cece_data", {}) or {}).get("streams") or []:
        variables = stream.get("variables")
        if isinstance(variables, Mapping):
            fields.update(variables.values())
        elif variables:
            fields.update(
                variable if isinstance(variable, str) else variable.get("model", "")
                for variable in variables
            )
        elif stream.get("name"):
            fields.add(stream["name"])
    return fields


def _scheme_import_contract(config, levels):
    fields = set()
    units = {}
    for scheme in config.get("physics_schemes", []) or []:
        name = scheme.get("name")
        if not name:
            continue
        options = dict(scheme.get("options") or {})
        if name == "megan3":
            data = Path(__file__).parent / "data" / "speciation"
            options.setdefault("mechanism_file", str(data / "spc_cb6.yaml"))
            options.setdefault("speciation_file", str(data / "map_cb6.yaml"))
        try:
            descriptor = _cece_core.describe_scheme(
                name, yaml.safe_dump(options), levels
            )
        except CeceConfigError as error:
            if not str(error).startswith("Scheme has no reviewed column contract"):
                raise
            # Registered schemes without a reviewed generic field descriptor
            # remain usable by the native simulation, but cannot be inferred
            # as external Python imports here. Other configuration errors
            # (e.g. bad options for a scheme with a contract) still surface.
            continue
        for spec in descriptor.fields:
            if not spec.output:
                fields.add(spec.name)
                units[spec.name] = spec.units
    return fields, units


def _configured_import_contract(config, levels):
    """Collect field names and known units consumed by the CECE execution.

    Parameters
    ----------
    config : dict
        Parsed CECE driver configuration.
    levels : int
        Number of vertical levels used for scheme descriptors.

    Returns
    -------
    tuple of (set of str, dict)
        Import field names and their known canonical units.
    """
    fields = _species_import_fields(config) | _stream_import_fields(config)
    units = {}
    for section in ("meteorology", "scale_factors", "masks"):
        mapping = config.get(section, {}) or {}
        if isinstance(mapping, Mapping):
            for source, target in mapping.items():
                fields.add(source)
                fields.add(target)

    scheme_fields, scheme_units = _scheme_import_contract(config, levels)
    fields.update(scheme_fields)
    units.update(scheme_units)

    import_fields = (config.get("nuopc", {}) or {}).get("import_fields", {}) or {}
    for name, definition in import_fields.items():
        fields.add(name)
        if isinstance(definition, Mapping) and definition.get("units"):
            units[name] = definition["units"]

    for section in ("meteorology", "scale_factors", "masks"):
        mapping = config.get(section, {}) or {}
        if isinstance(mapping, Mapping):
            for source, target in mapping.items():
                if target in units:
                    units[source] = units[target]
                elif source in units:
                    units[target] = units[source]

    return {name for name in fields if isinstance(name, str) and name}, units


class Simulation:
    """Run a configured, single-rank CECE simulation through the shared facade.

    Parameters
    ----------
    config : str or pathlib.Path
        Path to a CECE driver YAML file. The native driver controls ingestion,
        output writing, and scheduling according to this configuration.

    Notes
    -----
    Only one full simulation may be active per process. Python simulation
    currently supports rectilinear grids and one MPI rank. External imports
    accept surface fields and profiles matching the configured vertical grid.
    """

    def __init__(self, config):
        from . import _cece_simulation

        path = Path(config)
        with path.open(encoding="utf-8") as stream:
            config_data = yaml.safe_load(stream)
        clock = config_data["driver"]
        self._next = _seconds(clock["start_time"])
        self._end = _seconds(clock["end_time"])
        self._dt = float(clock["timestep_seconds"])
        if not math.isfinite(self._dt) or self._dt <= 0 or self._end <= self._next:
            raise ValueError(
                "Simulation requires a positive timestep and end time after start"
            )
        _cece_core.initialize_kokkos()
        if not _cece_simulation.kokkos_initialized():
            raise RuntimeError(
                "CECE simulation and physics extensions require the same shared Kokkos runtime"
            )
        self._native = _cece_simulation.Simulation(str(path))
        try:
            geo = self._native.geometry()
            levels = tuple(range(geo["nz"]))
            if geo["topology"] != 0:
                raise ValueError(
                    "Python simulation currently requires a rectilinear grid"
                )
            self._grid = Grid.structured(
                longitude=geo["longitude"], latitude=geo["latitude"], levels=levels
            )
            self._shape = (geo["nx"], geo["j1"] - geo["j0"], geo["nz"])
            self._configured_import_fields, self._configured_import_units = (
                _configured_import_contract(config_data, geo["nz"])
            )
        except Exception:
            self._native.close()
            raise
        self._index = 0
        self._complete = False
        self._closed = False
        self._failed = False
        self._config_data = config_data

    @property
    def grid(self):
        """Resolved global geometry.

        Returns
        -------
        Grid
            Resolved global geometry.
        """
        return self._grid

    @property
    def complete(self):
        """Whether the configured simulation has completed.

        Returns
        -------
        bool
            Whether the configured simulation has completed.
        """
        return self._complete

    def step(self, *, time, dt):
        """Advance a configured interval and return owned output snapshots.

        Parameters
        ----------
        time : str, datetime.datetime, numpy.datetime64 or float
            Interval start, as UTC or epoch seconds.
        dt : float
            Interval duration in seconds; must equal the configured timestep.

        Returns
        -------
        xarray.Dataset
            Configured output fields at interval end, with independent arrays.
        """
        if self._closed:
            raise RuntimeError("CECE simulation is closed")
        if self._failed:
            raise RuntimeError("CECE simulation failed; create a new instance")
        start = _seconds(time)
        duration = float(dt)
        if (
            self._complete
            or abs(start - self._next) > 1e-6
            or duration != self._dt
            or start != int(start)
            or duration != int(duration)
        ):
            raise ValueError("Simulation steps must follow the configured clock")
        end = start + duration
        if end > self._end + 1e-6:
            raise ValueError("Simulation step exceeds configured end time")

        def iso(value):
            return datetime.fromtimestamp(value, timezone.utc).strftime(
                "%Y-%m-%dT%H:%M:%S"
            )

        try:
            self._complete = self._native.step(iso(start), iso(end), self._index)
        except Exception:
            self._failed = True
            raise
        self._next = end
        self._index += 1
        import xarray as xr

        output = {}
        for name in self._native.output_names():
            values = (
                np
                .asarray(self._native.snapshot(name), dtype=float)
                .reshape(self._shape, order="F")
                .copy()
            )
            output[name] = (
                ("latitude", "longitude", "level"),
                values.transpose(1, 0, 2),
            )
        return xr.Dataset(
            output,
            coords={
                "longitude": list(self._grid.longitude),
                "latitude": list(self._grid.latitude),
                "level": list(self._grid.levels),
            },
        )

    def _prepare_labeled_input(self, source_name, name, value):
        units = value.attrs.get("units")
        if not isinstance(units, str) or not units.strip():
            raise ValueError(f"External field {source_name!r} units are required")
        expected_units = self._configured_import_units.get(name)
        if (
            expected_units
            and expected_units not in ("caller", "source_contract")
            and _UNIT_ALIASES.get(units, units) != expected_units
        ):
            raise ValueError(
                f"External field {source_name!r} has units {units!r}; expected {expected_units!r}"
            )
        allowed_dims = (
            {"longitude", "latitude"},
            {"longitude", "latitude", "level"},
        )
        if set(value.dims) not in allowed_dims:
            raise ValueError(
                f"External field {source_name!r} must have longitude, latitude, and optional level dimensions"
            )
        self._validate_horizontal_coordinates(source_name, value)
        dims = self._validate_level_coordinates(source_name, value)
        return np.asarray(value.transpose(*dims).values, dtype=float)

    @staticmethod
    def _coordinates_match(actual, expected):
        actual = np.asarray(actual)
        expected = np.asarray(expected)
        return actual.shape == expected.shape and np.allclose(
            actual, expected, rtol=0, atol=1e-10
        )

    def _validate_horizontal_coordinates(self, source_name, value):
        for coordinate, expected in (
            ("longitude", self._grid.longitude),
            ("latitude", self._grid.latitude),
        ):
            if coordinate not in value.coords:
                raise ValueError(
                    f"External field {source_name!r}: {coordinate} coordinates are required"
                )
            if not self._coordinates_match(value[coordinate], expected):
                raise ValueError(
                    f"External field {source_name!r} coordinates do not match the simulation grid"
                )

    def _validate_level_coordinates(self, source_name, value):
        if "level" not in value.dims:
            return ("latitude", "longitude")
        if "level" not in value.coords:
            raise ValueError(
                f"External field {source_name!r}: level coordinates are required"
            )
        if not self._coordinates_match(value["level"], self._grid.levels):
            raise ValueError(
                f"External field {source_name!r} level coordinates do not match the simulation grid"
            )
        return ("latitude", "longitude", "level")

    def _prepare_external_field(self, source_name, name, value):
        if hasattr(value, "dims") and hasattr(value, "attrs"):
            array = self._prepare_labeled_input(source_name, name, value)
        else:
            array = np.asarray(value, dtype=float)
        nx, ny, grid_nz = self._shape
        if array.shape not in ((ny, nx), (ny, nx, grid_nz)):
            raise ValueError(
                f"External field {name!r} has shape {array.shape}; expected {(ny, nx)} or {(ny, nx, grid_nz)}"
            )
        if not np.isfinite(array).all():
            raise ValueError(f"External field {name!r} contains non-finite values")
        # Public fields use (latitude, longitude[, level]); native staging
        # stores (longitude, latitude[, level]) in Fortran order.
        native = array.T if array.ndim == 2 else array.transpose(1, 0, 2)
        return np.asfortranarray(native)

    def _validate_input_ownership(self, prepared):
        file_targets = _stream_import_fields(self._config_data)
        config_mapping = {}
        for section in ("meteorology", "scale_factors", "masks"):
            config_mapping.update(self._config_data.get(section, {}) or {})
        normalized_files = {config_mapping.get(name, name) for name in file_targets}
        conflicts = normalized_files.intersection(
            config_mapping.get(name, name) for name in prepared
        )
        if conflicts:
            raise ValueError(
                f"External inputs conflict with configured file streams: {sorted(conflicts)}"
            )

    def set_inputs(self, data, mapping=None):
        """Stage external surface or profile fields for the next and later steps.

        Parameters
        ----------
        data : mapping or xarray.Dataset
            Fields in canonical CECE units. NumPy fields use
            ``(latitude, longitude)`` for surfaces or
            ``(latitude, longitude, level)`` for profiles, matching
            ``Simulation.grid.shape``. Labeled fields must
            declare units, may reorder these named dimensions, and must carry
            coordinates matching this simulation grid. Units are checked when
            the configured scheme declares a concrete field unit; source-contract
            fields require unit metadata but leave its interpretation to the source.
        mapping : mapping, optional
            Rename input data variables to CECE import field names.

        Raises
        ------
        ValueError
            If a field has invalid dimensions or coordinates, maps to a
            duplicate producer, is not consumed by the configured run, or is
            also produced by a configured stream.
        TypeError
            If ``data`` is not a mapping or xarray Dataset.

        Notes
        -----
        Updates are copied into native-owned storage and applied after file
        ingestion, immediately before the physics step. A repeated call
        replaces only the named fields; other staged values persist.
        """
        if self._closed or self._failed:
            raise RuntimeError("CECE simulation is closed or failed")
        if not isinstance(data, Mapping) and not hasattr(data, "data_vars"):
            raise TypeError("Inputs must be a mapping or xarray Dataset")
        if mapping is None:
            mapping = {}
        elif not isinstance(mapping, Mapping):
            raise TypeError(
                "mapping must be a mapping of source names to CECE field names"
            )
        else:
            mapping = dict(mapping)
        variables = list(data.data_vars) if hasattr(data, "data_vars") else list(data)
        prepared = {}
        nx, ny, _ = self._shape
        for source_name in variables:
            name = mapping.get(source_name, source_name)
            if not isinstance(name, str) or not name:
                raise ValueError("Input mappings must resolve to non-empty field names")
            if name not in self._configured_import_fields:
                raise ValueError(f"unknown configured input {name!r}")
            if name in prepared:
                raise ValueError(f"Multiple external inputs map to {name!r}")
            prepared[name] = self._prepare_external_field(
                source_name, name, data[source_name]
            )

        self._validate_input_ownership(prepared)

        # Validate the entire update above before changing the native model.
        for name, array in prepared.items():
            nz = array.shape[2] if array.ndim == 3 else 1
            self._native.set_input(name, array, nx, ny, nz)

    def close(self):
        """Release simulation resources without finalizing the host runtime."""
        if not self._closed:
            rc = self._native.close()
            self._closed = True
            if rc:
                raise RuntimeError(
                    "CECE simulation teardown reported an error; see native log"
                )

    def __enter__(self):
        if self._closed:
            raise RuntimeError("CECE simulation is closed")
        return self

    def __exit__(self, *args):
        self.close()
