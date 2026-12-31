"""
Configuration classes for the CECE Python interface.

Provides dataclass-based configuration objects for emission layers, vertical
distribution, physics schemes, data streams, and the top-level ``CeceConfig``
container. Supports loading from YAML files or dictionaries, validation, and
serialization.

See Also
--------
cece.utils.load_config : Load configuration from various sources.
cece.initialize : Initialize CECE with a configuration.
"""

from __future__ import annotations

import math
import re
from collections.abc import Mapping
from dataclasses import dataclass, field
from datetime import datetime
from enum import Enum, unique
from pathlib import Path
from typing import Any

from pydantic import (
    BaseModel,
    ConfigDict,
    StrictFloat,
    StrictInt,
    ValidationError,
    ValidationInfo,
    field_validator,
    model_validator,
)

try:
    from enum import StrEnum
except ImportError:

    class StrEnum(str, Enum):
        __str__ = str.__str__
        __format__ = str.__format__


# Support both package (relative) and direct-module import
try:
    from .earthaccess_resolver import EarthAccessStreamConfig, validate_short_names
except ImportError:
    try:
        from earthaccess_resolver import EarthAccessStreamConfig, validate_short_names  # type: ignore[no-redef]
    except ImportError:
        import importlib.util
        import sys
        from pathlib import Path

        module = sys.modules.get("earthaccess_resolver")
        if module is None:
            resolver_path = Path(__file__).with_name("earthaccess_resolver.py")
            spec = importlib.util.spec_from_file_location(
                "earthaccess_resolver", resolver_path
            )
            if spec is None or spec.loader is None:
                raise ImportError(
                    f"Cannot load EarthAccess resolver from {resolver_path}"
                )
            module = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = module
            spec.loader.exec_module(module)
        EarthAccessStreamConfig = module.EarthAccessStreamConfig
        validate_short_names = module.validate_short_names


def _bounding_box_from_grid(
    grid: dict,
) -> tuple[float, float, float, float] | None:
    """Derive an earthaccess ``(west, south, east, north)`` bounding box from a
    CECE ``driver.grid`` block, or ``None`` if the extents are not present."""
    if not grid:
        return None
    required = ("lon_min", "lon_max", "lat_min", "lat_max")
    if not all(key in grid for key in required):
        return None
    return (
        float(grid["lon_min"]),
        float(grid["lat_min"]),
        float(grid["lon_max"]),
        float(grid["lat_max"]),
    )


def _require_mapping(value: Any, where: str) -> Mapping:
    if not isinstance(value, Mapping):
        raise ValueError(f"{where} must be a mapping")
    return value


def _reject_unknown_keys(data: Mapping, allowed: set[str], where: str) -> None:
    unknown = sorted(set(data) - allowed, key=str)
    if unknown:
        key = unknown[0]
        message = f"{where}: unknown key {key!r}"
        if where.startswith("physics_schemes[") and key in {
            "input_mapping",
            "output_mapping",
        }:
            message += f"; put {key!r} under 'options'"
        raise ValueError(message)


def _validate_string(value: Any, where: str, allow_empty: bool = False) -> str:
    if not isinstance(value, str) or (not allow_empty and not value.strip()):
        raise ValueError(f"{where} must be a non-empty string")
    return value


def _validate_integer(value: Any, where: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{where} must be an integer")
    return value


def _validate_finite_number(value: Any, where: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{where} must be a number")
    number = float(value)
    if not math.isfinite(number):
        raise ValueError(f"{where} must be finite")
    return number


def _validate_string_list(value: Any, where: str) -> list[str]:
    if not isinstance(value, list) or any(not isinstance(item, str) for item in value):
        raise ValueError(f"{where} must be a list of strings")
    return value


def _validate_string_mapping(value: Any, where: str) -> dict[str, str]:
    data = _require_mapping(value, where)
    result: dict[str, str] = {}
    for key, item in data.items():
        if not isinstance(key, str) or not isinstance(item, str):
            raise ValueError(f"{where} must map strings to strings")
        result[key] = item
    return result


def _validate_global_attributes(
    value: Any, where: str
) -> dict[str, str | int | float | bool]:
    attributes = dict(_require_mapping(value, where))
    for key, item in attributes.items():
        if not isinstance(key, str) or not key.strip():
            raise ValueError(f"{where} keys must be non-empty strings")
        if not isinstance(item, (str, int, float, bool)):
            raise ValueError(f"{where}.{key} must be a string, number, or boolean")
        if isinstance(item, float) and not math.isfinite(item):
            raise ValueError(f"{where}.{key} must be finite")
        if any(ord(char) < 32 or ord(char) == 127 for char in key + str(item)):
            raise ValueError(
                f"{where} keys and values must not contain control characters"
            )
    return attributes


def _validate_temporal_factors(factors: Any) -> None:
    if not isinstance(factors, list) or not factors:
        raise ValueError("factors must be a non-empty list")
    for factor in factors:
        if isinstance(factor, bool) or not isinstance(factor, (int, float)):
            raise ValueError("factors must contain numbers")
        if not math.isfinite(factor) or factor < 0:
            raise ValueError("factors must be finite and non-negative")


def _parse_temporal_factors(factors: Any) -> list[float]:
    _validate_temporal_factors(factors)
    return factors


@dataclass
class VerticalDistributionConfig:
    """
    Vertical distribution parameters for emission layers.

    Controls how emissions are distributed across vertical model levels using
    one of several methods: single layer, layer range, pressure range, height
    range, or planetary boundary layer scaling.

    Parameters
    ----------
    method : str, optional
        Distribution method. One of ``"single"``, ``"range"``,
        ``"pressure"``, ``"height"``, ``"pbl"``. Default is ``"single"``.
    layer_start : int, optional
        Starting model layer index (for ``"range"`` method). Default is 0.
    layer_end : int, optional
        Ending model layer index (for ``"range"`` method). Default is 0.
    p_start : float, optional
        Starting pressure in Pa (for ``"pressure"`` method). Default is 0.0.
    p_end : float, optional
        Ending pressure in Pa (for ``"pressure"`` method). Default is 0.0.
    h_start : float, optional
        Starting height in meters (for ``"height"`` method). Default is 0.0.
    h_end : float, optional
        Ending height in meters (for ``"height"`` method). Default is 0.0.

    Examples
    --------
    >>> vdist = VerticalDistributionConfig(method="range", layer_start=0, layer_end=5)
    >>> vdist.validate()
    """

    method: str = "single"
    layer_start: int = 0
    layer_end: int = 0
    p_start: float = 0.0
    p_end: float = 0.0
    h_start: float = 0.0
    h_end: float = 0.0

    def validate(self) -> None:
        """
        Validate vertical distribution parameters.

        Raises
        ------
        ValueError
            If ``method`` is not recognized, or if range parameters are
            negative or inverted (start > end).
        """
        valid_methods = ["single", "range", "pressure", "height", "pbl"]
        if not isinstance(self.method, str):
            raise ValueError("vdist method must be a string")
        if self.method not in valid_methods:
            raise ValueError(
                f"Invalid vdist_method: {self.method}. Must be one of {valid_methods}"
            )

        _validate_integer(self.layer_start, "vdist.layer_start")
        _validate_integer(self.layer_end, "vdist.layer_end")
        _validate_finite_number(self.p_start, "vdist.p_start")
        _validate_finite_number(self.p_end, "vdist.p_end")
        _validate_finite_number(self.h_start, "vdist.h_start")
        _validate_finite_number(self.h_end, "vdist.h_end")
        if min(self.layer_start, self.layer_end) < 0:
            raise ValueError("vdist layer indices must be non-negative")
        if min(self.p_start, self.p_end, self.h_start, self.h_end) < 0:
            raise ValueError("vdist pressure and height values must be non-negative")

        if self.method == "range" and self.layer_start > self.layer_end:
            raise ValueError("layer_start must be <= layer_end")

        if self.method == "pressure" and self.p_start > self.p_end:
            raise ValueError("p_start must be <= p_end")

        if self.method == "height" and self.h_start > self.h_end:
            raise ValueError("h_start must be <= h_end")

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "vdist"
    ) -> VerticalDistributionConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {
                "method",
                "layer_start",
                "layer_end",
                "p_start",
                "p_end",
                "h_start",
                "h_end",
            },
            where,
        )
        result = cls(**values)
        result.validate()
        return result


@dataclass
class EmissionLayer:
    """
    Configuration for a single emission layer.

    Represents one data layer contributing to a species' total emissions,
    with operation type, scaling, masking, and temporal cycle settings.

    Parameters
    ----------
    field_name : str
        Name of the data field in the import state.
    operation : str, optional
        How this layer combines with others. One of ``"add"``, ``"replace"``,
        ``"scale"``. Default is ``"add"``.
    masks : list of str, optional
        Names of mask fields to apply. Default is an empty list.
    scale : float, optional
        Multiplicative scale factor. Default is 1.0.
    hierarchy : int, optional
        Priority level for layer stacking. Default is 0.
    vdist : VerticalDistributionConfig, optional
        Vertical distribution configuration. Default is a new
        ``VerticalDistributionConfig`` instance.
    diurnal_cycle : str or None, optional
        Name of the diurnal temporal cycle to apply. Default is ``None``.
    weekly_cycle : str or None, optional
        Name of the weekly temporal cycle to apply. Default is ``None``.
    seasonal_cycle : str or None, optional
        Name of the seasonal temporal cycle to apply. Default is ``None``.

    Examples
    --------
    >>> layer = EmissionLayer(field_name="CO_ANTHRO", operation="add", scale=1.5)
    >>> layer.validate()
    """

    field_name: str
    operation: str = "add"
    masks: list[str] = field(default_factory=list)
    scale: float = 1.0
    hierarchy: int = 0
    category: str = "1"
    scale_fields: list[str] = field(default_factory=list)
    vdist: VerticalDistributionConfig = field(
        default_factory=VerticalDistributionConfig
    )
    diurnal_cycle: str | None = None
    weekly_cycle: str | None = None
    seasonal_cycle: str | None = None
    use_local_time: bool = False

    def validate(self) -> None:
        """
        Validate emission layer parameters.

        Raises
        ------
        ValueError
            If ``field_name`` is empty, ``operation`` is not recognized,
            ``scale`` is negative, or vertical distribution is invalid.
        """
        _validate_string(self.field_name, "field")
        _validate_string(self.operation, "operation")
        if self.operation not in ["add", "replace", "scale"]:
            raise ValueError(f"Invalid operation: {self.operation}")
        _validate_finite_number(self.scale, "scale")
        _validate_integer(self.hierarchy, "hierarchy")
        if self.hierarchy < 0:
            raise ValueError("hierarchy must be non-negative")
        _validate_string(self.category, "category")
        _validate_string_list(self.masks, "mask")
        _validate_string_list(self.scale_fields, "scale_fields")
        for key in ("diurnal_cycle", "weekly_cycle", "seasonal_cycle"):
            value = getattr(self, key)
            if value is not None:
                _validate_string(value, key)
        if not isinstance(self.use_local_time, bool):
            raise ValueError("use_local_time must be a boolean")
        if self.scale < 0:
            raise ValueError("scale must be non-negative")
        self.vdist.validate()

    @classmethod
    def from_dict(cls, data: Mapping[str, Any], where: str = "layer") -> EmissionLayer:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {
                "field",
                "operation",
                "mask",
                "scale",
                "hierarchy",
                "category",
                "scale_fields",
                "diurnal_cycle",
                "weekly_cycle",
                "seasonal_cycle",
                "vdist",
                "use_local_time",
            },
            where,
        )
        if "field" not in values or "operation" not in values:
            missing = "field" if "field" not in values else "operation"
            raise ValueError(f"{where}: missing required key {missing!r}")
        masks = values.get("mask", [])
        if isinstance(masks, str):
            masks = [masks]
        elif not isinstance(masks, list) or any(
            not isinstance(mask, str) for mask in masks
        ):
            raise ValueError(f"{where}.mask must be a string or list of strings")
        vdist_data = values.get("vdist", {})
        vdist = VerticalDistributionConfig.from_dict(vdist_data, f"{where}.vdist")
        result = cls(
            field_name=values["field"],
            operation=values["operation"],
            masks=masks,
            scale=values.get("scale", 1.0),
            hierarchy=values.get("hierarchy", 0),
            category=values.get("category", "1"),
            scale_fields=values.get("scale_fields", []),
            vdist=vdist,
            diurnal_cycle=values.get("diurnal_cycle"),
            weekly_cycle=values.get("weekly_cycle"),
            seasonal_cycle=values.get("seasonal_cycle"),
            use_local_time=values.get("use_local_time", False),
        )
        try:
            result.validate()
        except ValueError as error:
            raise ValueError(f"{where}: {error}") from error
        return result


@dataclass
class LocalTimeConfig:
    """
    Configuration for the local-time service.

    Opt-in: when disabled (the default) no UTC-offset grid is opened and
    temporal scaling behaves exactly as the pre-feature UTC path.

    Parameters
    ----------
    enabled : bool, optional
        Master switch for local-time temporal scaling. Default is ``False``.
    grid_file : str or None, optional
        Path to the RLE UTC-offset grid (e.g. ``data/utc_grid_720r.rle``).
        ``None``/empty means the repository default. Default is ``None``.
    """

    enabled: bool = False
    grid_file: str | None = None

    def validate(self) -> None:
        """Validate local-time parameters."""
        if not isinstance(self.enabled, bool):
            raise ValueError("local_time.enabled must be a boolean")
        if self.grid_file is not None:
            _validate_string(self.grid_file, "local_time.grid_file")

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "local_time"
    ) -> LocalTimeConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(values, {"enabled", "grid_file"}, where)
        result = cls(
            enabled=values.get("enabled", False),
            grid_file=values.get("grid_file"),
        )
        result.validate()
        return result


_FIRE_SPECIES = (
    "CO2",
    "CO",
    "CH4",
    "PM25",
    "TPM",
    "SO2",
    "OC",
    "BC",
    "NOX",
    "NH3",
    "VOC",
)
_FIRE_TARGETS = {"AM4", "CB6", "CRACMM2", "RACM2", "GOCART2G"}


def _validate_fire_options(options: Any) -> None:  # noqa: C901, PLR0915
    where = "fire.options"
    values = _require_mapping(options, where)
    _reject_unknown_keys(
        values,
        {
            "mode",
            "input_provider",
            "source_manifest",
            "input_manifest",
            "product_adapter",
            "product_time_allocation",
            "product_time_profile",
            "scientific_profile",
            "mechanism_file",
            "fire_mapping_file",
            "target_id",
            "target_version",
            "chemistry_state",
            "requested_species",
            "native_diagnostic_species",
            "missing_policy",
            "reconstruction_policy",
            "max_gap_seconds",
            "cutoff_mode",
            "availability_cutoff",
            "cutoff_schedule",
            "max_observation_age_seconds",
            "scaling",
            "input_mapping",
            "output_mapping",
        },
        where,
    )

    def text(key: str, default: str | None = None) -> str:
        if key not in values:
            if default is not None:
                return default
            raise ValueError(f"{where}.{key}: is required")
        return _validate_string(values[key], f"{where}.{key}")

    def choice(key: str, allowed: set[str], default: str | None = None) -> str:
        value = text(key, default)
        if value not in allowed:
            raise ValueError(f"{where}.{key}: must be one of {sorted(allowed)}")
        return value

    def prohibit(key: str) -> None:
        if key in values:
            raise ValueError(
                f"{where}.{key}: is prohibited for the selected mode/policy"
            )

    def positive(key: str, required: bool = False) -> None:
        if key not in values:
            if required:
                raise ValueError(f"{where}.{key}: is required")
            return
        value = _validate_integer(values[key], f"{where}.{key}")
        if not 0 < value <= 2147483647:
            raise ValueError(
                f"{where}.{key}: must be a positive integer no larger than 2147483647"
            )

    mode = choice("mode", {"product", "derive_frp"})
    provider = choice("input_provider", {"prepared", "coupled"})
    source_manifest = text("source_manifest", "")
    if provider == "prepared":
        input_manifest = text("input_manifest")
    else:
        prohibit("input_manifest")
        input_manifest = ""
    if (
        source_manifest
        and input_manifest
        and Path(source_manifest).resolve() == Path(input_manifest).resolve()
    ):
        raise ValueError(
            f"{where}.source_manifest: must be distinct from input_manifest"
        )
    chemistry = choice("chemistry_state", {"bulk", "target_specific"}, "bulk")
    if mode == "product":
        text("product_adapter")
        allocation = choice(
            "product_time_allocation", {"uniform", "source_resolved", "profile"}
        )
        if allocation == "profile":
            text("product_time_profile")
        else:
            prohibit("product_time_profile")
        prohibit("scientific_profile")
    else:
        for key in (
            "product_adapter",
            "product_time_allocation",
            "product_time_profile",
        ):
            prohibit(key)
        if chemistry != "bulk":
            raise ValueError(
                f"{where}.chemistry_state: derive_frp requires bulk chemistry"
            )
        text("scientific_profile")
    text("mechanism_file")
    if chemistry == "bulk":
        text("fire_mapping_file")
    else:
        prohibit("fire_mapping_file")
    choice("target_id", _FIRE_TARGETS)
    text("target_version")
    species = values.get("requested_species", list(_FIRE_SPECIES))
    _validate_string_list(species, f"{where}.requested_species")
    if (
        not species
        or len(set(species)) != len(species)
        or any(item not in _FIRE_SPECIES for item in species)
    ):
        raise ValueError(
            f"{where}.requested_species: requires a nonempty unique list of canonical bulk species"
        )
    if "native_diagnostic_species" in values:
        diagnostics = values["native_diagnostic_species"]
        if mode != "product" or provider != "prepared" or chemistry != "bulk":
            raise ValueError(
                f"{where}.native_diagnostic_species: requires prepared bulk-product mode"
            )
        _validate_string_list(diagnostics, f"{where}.native_diagnostic_species")
        if (
            not diagnostics
            or len(set(diagnostics)) != len(diagnostics)
            or any(item not in {"PM25", "TPM", "NOX", "VOC"} for item in diagnostics)
            or set(species).intersection(diagnostics)
        ):
            raise ValueError(
                f"{where}.native_diagnostic_species: requires unique PM25, TPM, NOX or VOC entries separate from requested_species"
            )
    missing = choice("missing_policy", {"error", "reconstruct"}, "error")
    if missing == "reconstruct":
        text("reconstruction_policy")
        positive("max_gap_seconds", required=True)
    else:
        prohibit("reconstruction_policy")
        prohibit("max_gap_seconds")
    positive(
        "max_observation_age_seconds",
        required=mode == "derive_frp" or missing == "reconstruct",
    )
    cutoff = choice("cutoff_mode", {"fixed", "host_supplied"})
    if cutoff == "fixed":
        timestamp = text("availability_cutoff")
        if (
            re.fullmatch(
                r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z", timestamp
            )
            is None
        ):
            raise ValueError(
                f"{where}.availability_cutoff: requires Gregorian YYYY-MM-DDTHH:MM:SSZ"
            )
        try:
            datetime.strptime(timestamp, "%Y-%m-%dT%H:%M:%SZ")
        except ValueError as error:
            raise ValueError(f"{where}.availability_cutoff: {error}") from error
        prohibit("cutoff_schedule")
    else:
        prohibit("availability_cutoff")
        text("cutoff_schedule", "" if provider == "coupled" else None)
    text("scaling", "none")
    for key in ("input_mapping", "output_mapping"):
        if key in values:
            mapping = _validate_string_mapping(values[key], f"{where}.{key}")
            for name, value in mapping.items():
                _validate_string(name, f"{where}.{key} key")
                _validate_string(value, f"{where}.{key}.{name}")
            if key == "output_mapping" and len(set(mapping.values())) != len(mapping):
                raise ValueError(f"{where}.output_mapping: output names must be unique")


@dataclass
class PhysicsSchemeConfig:
    """
    Configuration for a physics scheme plugin.

    Parameters
    ----------
    name : str
        Name of the physics scheme (e.g., ``"megan"``, ``"sea_salt"``).
    language : str, optional
        Implementation language. One of ``"cpp"``, ``"fortran"``,
        ``"python"``. Default is ``"cpp"``.
    options : dict, optional
        Scheme-specific options as key-value pairs. Default is an empty dict.

    Examples
    --------
    >>> scheme = PhysicsSchemeConfig(name="megan", language="cpp")
    >>> scheme.validate()
    """

    name: str
    language: str = "cpp"
    options: dict[str, Any] = field(default_factory=dict)
    refresh_interval_seconds: int = 0

    def validate(self) -> None:
        """
        Validate physics scheme parameters.

        Raises
        ------
        ValueError
            If ``name`` is empty or ``language`` is not recognized.
        """
        _validate_string(self.name, "scheme name")
        _validate_string(self.language, "language")
        if self.language not in [
            "cpp",
            "c++",
            "cxx",
            "fortran",
            "f90",
            "f",
            "python",
            "py",
        ]:
            raise ValueError(f"Invalid language: {self.language}")
        _require_mapping(self.options, "scheme options")
        if self.name == "fire":
            _validate_fire_options(self.options)
        _validate_integer(self.refresh_interval_seconds, "refresh_interval_seconds")
        if self.refresh_interval_seconds < 0:
            raise ValueError("refresh_interval_seconds must be non-negative")

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "physics scheme"
    ) -> PhysicsSchemeConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {"name", "language", "options", "refresh_interval_seconds"},
            where,
        )
        result = cls(
            name=values.get("name", ""),
            language=values.get("language", "cpp"),
            options=values.get("options", {}),
            refresh_interval_seconds=values.get("refresh_interval_seconds", 0),
        )
        try:
            result.validate()
        except ValueError as error:
            raise ValueError(f"{where}: {error}") from error
        return result


@dataclass
class DataVariableConfig:
    """A file-to-model variable mapping in a data stream."""

    file: str
    model: str
    levels: int | None = None

    def validate(self) -> None:
        _validate_string(self.file, "variable file")
        _validate_string(self.model, "variable model")
        if self.levels is not None:
            _validate_integer(self.levels, "variable levels")
            if self.levels < 1:
                raise ValueError("variable levels must be >= 1")

    @classmethod
    def from_dict(cls, data: Any, where: str = "variable") -> DataVariableConfig:
        if isinstance(data, str):
            result = cls(file=data, model=data)
        else:
            values = _require_mapping(data, where)
            _reject_unknown_keys(values, {"file", "model", "levels"}, where)
            if "model" not in values:
                raise ValueError(f"{where}: missing required key 'model'")
            model_name = values["model"]
            result = cls(
                file=values.get("file", model_name),
                model=model_name,
                levels=values.get("levels"),
            )
        try:
            result.validate()
        except ValueError as error:
            raise ValueError(f"{where}: {error}") from error
        return result


# Names the NetCDF writer always owns. A ``diagnostics:variables`` entry may
# never reuse one; kept in sync with ``IsWriterManagedName`` in
# ``include/cece/cece_config.hpp``.
_WRITER_MANAGED_NAMES = frozenset({
    "lon",
    "lat",
    "lev",
    "time",
    "lon_bnds",
    "lat_bnds",
    "mesh",
})


class GeometryReconstruction(str, Enum):
    """Supported geometry reconstruction policies (also compatible with Python 3.10)."""

    NONE = "none"
    RECTILINEAR_MIDPOINT = "rectilinear_midpoint"
    GAUSSIAN_LATLON = "gaussian_latlon"
    CURVILINEAR_APPROXIMATE = "curvilinear_approximate"


@unique
class DataStreamKind(StrEnum):
    GRID = "grid"
    POINT = "point"


_STREAM_ENUM_VALUES = {
    "taxmode": {"cycle", "extend", "limit"},
    "tintalgo": {"linear", "nearest"},
    "mapalgo": {
        "passthrough",
        "nearest",
        "near",
        "nn",
        "bilinear",
        "bilin",
        "bi",
        "cubic",
        "bicubic",
        "cu",
        "conss",
        "conservative2nd",
        "cons2nd",
        "consd",
        "conservative",
        "cons",
        "conservative1st",
    },
    "cadence": {"series", "daily", "monthly", "hourly", "weekly", "stepwise", "step"},
    "time_label": {"auto", "start", "center", "end"},
    "data_model": {"classic", "enhanced", "auto"},
}


@dataclass
class DataStreamConfig:
    """
    Configuration for a TIDE data stream.

    Parameters
    ----------
    name : str
        Stream identifier.
    file_paths : list of str, optional
        Paths to data files. Default is an empty list.
    variables : list of DataVariableConfig, optional
        File-to-model variable mappings. When omitted or empty, the stream
        name is mapped to itself.
    taxmode : str, optional
        Behavior when the simulation time falls outside the file's coverage.
        One of ``"cycle"`` (wrap), ``"extend"`` (clamp to the nearest end),
        or ``"limit"`` (fail). Default is ``"cycle"``.
    tintalgo : str, optional
        Time interpolation algorithm. One of ``"linear"``, ``"nearest"``.
        Default is ``"nearest"``.
    mapalgo : str, optional
        Spatial mapping algorithm. One of ``"bilinear"``, ``"consd"``,
        ``"nn"``, or ``"passthrough"``
        (skip regridding when data is already on the model grid).
        The default is ``"consd"`` for grid streams
        and ``"passthrough"`` for point streams; no other value is allowed
        for point streams.
    cadence : str, optional
        How file records are addressed. One of ``"series"`` (decode the
        file's time axis), ``"daily"``/``"monthly"`` (series with a calendar
        arithmetic fallback), ``"hourly"``/``"weekly"`` (climatological
        profile indexed by hour-of-day / day-of-week), or ``"stepwise"``
        (also spelled ``"step"``; ignore time and walk the record index).
        Default is ``"series"``.
    time_label : str, optional
        Position of each time coordinate relative to the implied valid interval
        associated with the data. One of ``"auto"``, ``"start"``, ``"center"``,
        or ``"end"``. Default is ``"auto"``.
    use_local_time : bool, optional
        For ``cadence="weekly"`` with ``tintalgo="nearest"`` only: select each
        cell's weekly record by its local weekday instead of the UTC weekday.
        Requires ``local_time.enabled``. Default is ``False``.

    Examples
    --------
    >>> stream = DataStreamConfig(
    ...     name="anthro_co",
    ...     file_paths=["co.nc"],
    ...     variables=[DataVariableConfig(file="CO_FILE", model="CO")],
    ... )
    """

    name: str
    file_paths: list[str] = field(default_factory=list)
    variables: list[DataVariableConfig] = field(default_factory=list)
    kind: str = "grid"
    format: str = ""
    taxmode: str = "cycle"
    tintalgo: str = "nearest"
    mapalgo: str | None = None
    cadence: str = "series"
    time_label: str = "auto"
    dtlimit: int = 1500000000
    yearFirst: int = 0
    yearLast: int = 0
    yearAlign: int = 0
    offset: int = 0
    meshfile: str = ""
    input_gridspec_file: str = ""
    geometry_reconstruction: str = "none"
    lev_dimname: str = "lev"
    time_var: str = "time"
    lon_var: str = "lon"
    lat_var: str = "lat"
    longitude_variable: str = ""
    latitude_variable: str = ""
    time_units: str = ""
    calendar: str = ""
    data_model: str = "auto"
    refresh_interval_seconds: int = 0
    use_local_time: bool = False

    def __post_init__(self) -> None:
        if self.mapalgo is None:
            self.mapalgo = "passthrough" if self.kind == "point" else "consd"

    def validate(self) -> None:
        """
        Validate data stream parameters.

        Raises
        ------
        ValueError
            If ``name`` or ``file_paths`` is empty, no variables are configured,
            or a stream option is invalid.
        """
        _validate_string(self.name, "stream name")
        if not self.file_paths:
            raise ValueError("file_paths cannot be empty")
        _validate_string_list(self.file_paths, "file")
        for path in self.file_paths:
            _validate_string(path, "file path")
        if not isinstance(self.variables, list) or any(
            not isinstance(variable, DataVariableConfig) for variable in self.variables
        ):
            raise ValueError("variables must contain DataVariableConfig objects")
        if not self.variables:
            raise ValueError("variables must be a non-empty list")
        for variable in self.variables:
            variable.validate()

        _validate_string(self.kind, "stream kind")
        try:
            DataStreamKind(self.kind)
        except ValueError:
            raise ValueError(f"Invalid kind: {self.kind}") from None

        _validate_string(self.format, "stream format", allow_empty=True)
        self._validate_point_stream()

        for key, allowed in _STREAM_ENUM_VALUES.items():
            value = _validate_string(getattr(self, key), key)
            if value not in allowed:
                raise ValueError(f"Invalid {key}: {value}")
        for key in (
            "dtlimit",
            "yearFirst",
            "yearLast",
            "yearAlign",
            "offset",
            "refresh_interval_seconds",
        ):
            _validate_integer(getattr(self, key), key)
        if self.dtlimit <= 0:
            raise ValueError("dtlimit must be positive")
        if (
            self.yearFirst != 0
            and self.yearLast != 0
            and self.yearLast < self.yearFirst
        ):
            raise ValueError("yearLast must be >= yearFirst")
        if self.refresh_interval_seconds < 0:
            raise ValueError("refresh_interval_seconds must be non-negative")
        self._validate_local_time()
        for key in (
            "meshfile",
            "input_gridspec_file",
            "geometry_reconstruction",
            "lev_dimname",
            "time_var",
            "lon_var",
            "lat_var",
            "longitude_variable",
            "latitude_variable",
            "time_units",
            "calendar",
        ):
            _validate_string(getattr(self, key), key, allow_empty=True)
        if self.geometry_reconstruction not in {
            value.value for value in GeometryReconstruction
        }:
            raise ValueError(
                f"Invalid geometry_reconstruction: {self.geometry_reconstruction}"
            )

    def _validate_point_stream(self) -> None:
        if self.kind == "point":
            if self.format not in ("volcano_rc", "point_nc"):
                raise ValueError(f"Invalid format for point stream: {self.format}")
            if self.mapalgo != "passthrough":
                raise ValueError("mapalgo must be passthrough on point streams")
            if self.meshfile:
                raise ValueError("meshfile is not permitted on point streams")
            if self.use_local_time:
                raise ValueError("use_local_time is not supported on point streams")
        else:
            if self.format:
                raise ValueError("format is not permitted on grid streams")

    def _validate_point_stream(self) -> None:
        if self.kind == "point":
            if self.format not in ("volcano_rc", "point_nc"):
                raise ValueError(f"Invalid format for point stream: {self.format}")
            if self.mapalgo != "passthrough":
                raise ValueError("mapalgo must be passthrough on point streams")
            if self.meshfile:
                raise ValueError("meshfile is not permitted on point streams")
            if self.use_local_time:
                raise ValueError("use_local_time is not supported on point streams")
        else:
            if self.format:
                raise ValueError("format is not permitted on grid streams")

    def _validate_local_time(self) -> None:
        if not isinstance(self.use_local_time, bool):
            raise ValueError("use_local_time must be a boolean")
        if not self.use_local_time:
            return
        if self.cadence != "weekly":
            raise ValueError("use_local_time is only supported with cadence: weekly")
        if self.tintalgo != "nearest":
            raise ValueError("use_local_time requires tintalgo: nearest")

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "data stream"
    ) -> DataStreamConfig:
        values = _require_mapping(data, where)
        allowed = {
            "name",
            "file",
            "variables",
            "kind",
            "format",
            "taxmode",
            "tintalgo",
            "mapalgo",
            "cadence",
            "time_label",
            "dtlimit",
            "yearFirst",
            "yearLast",
            "yearAlign",
            "offset",
            "meshfile",
            "input_gridspec_file",
            "gridspec_file",
            "geometry_reconstruction",
            "lev_dimname",
            "time_var",
            "lon_var",
            "lat_var",
            "longitude_variable",
            "latitude_variable",
            "time_units",
            "calendar",
            "data_model",
            "refresh_interval_seconds",
            "use_local_time",
        }
        _reject_unknown_keys(values, allowed, where)
        input_grid = values.get("input_gridspec_file", "")
        grid_alias = values.get("gridspec_file", "")
        if input_grid and grid_alias and input_grid != grid_alias:
            raise ValueError(
                f"{where}: input_gridspec_file and gridspec_file specify different paths"
            )
        files = values.get("file", [])
        if isinstance(files, str):
            files = [files]
        if not isinstance(files, list) or any(
            not isinstance(path, str) for path in files
        ):
            raise ValueError(f"{where}.file must be a string or list of strings")
        raw_variables = values.get("variables", [])
        if raw_variables is None:
            raw_variables = []
        if not isinstance(raw_variables, list):
            raise ValueError(f"{where}.variables must be a list")
        variables = [
            DataVariableConfig.from_dict(item, f"{where}.variables[{index}]")
            for index, item in enumerate(raw_variables)
        ]
        name = _validate_string(values.get("name", ""), f"{where}.name")
        if not variables:
            variables = [DataVariableConfig(file=name, model=name)]

        def normalized(key: str, default: str) -> str:
            return _validate_string(values.get(key, default), f"{where}.{key}").lower()

        kind = normalized("kind", "grid")
        format = _validate_string(
            values.get("format", ""), f"{where}.format", allow_empty=True
        ).lower()

        mapalgo = normalized("mapalgo", "passthrough" if kind == "point" else "consd")

        result = cls(
            name=name,
            file_paths=files,
            variables=variables,
            kind=kind,
            format=format,
            taxmode=normalized("taxmode", "cycle"),
            tintalgo=normalized("tintalgo", "nearest"),
            mapalgo=mapalgo,
            cadence=normalized("cadence", "series"),
            time_label=normalized("time_label", "auto"),
            dtlimit=values.get("dtlimit", 1500000000),
            yearFirst=values.get("yearFirst", 0),
            yearLast=values.get("yearLast", 0),
            yearAlign=values.get("yearAlign", 0),
            offset=values.get("offset", 0),
            meshfile=values.get("meshfile", ""),
            input_gridspec_file=input_grid or grid_alias,
            geometry_reconstruction=normalized("geometry_reconstruction", "none"),
            lev_dimname=values.get("lev_dimname", "lev"),
            time_var=values.get("time_var", "time"),
            lon_var=values.get("lon_var", "lon"),
            lat_var=values.get("lat_var", "lat"),
            longitude_variable=values.get("longitude_variable", ""),
            latitude_variable=values.get("latitude_variable", ""),
            time_units=values.get("time_units", ""),
            calendar=values.get("calendar", ""),
            data_model=normalized("data_model", "auto"),
            refresh_interval_seconds=values.get("refresh_interval_seconds", 0),
            use_local_time=values.get("use_local_time", False),
        )
        try:
            result.validate()
        except ValueError as error:
            raise ValueError(f"{where}: {error}") from error
        return result

    def to_dict(self) -> dict:
        if self.kind == "point" and self.mapalgo != "passthrough":
            raise ValueError("mapalgo must be passthrough on point streams")
        if self.kind == "point":
            _validate_string(self.meshfile, "meshfile", allow_empty=True)
            if self.meshfile:
                raise ValueError("meshfile is not permitted on point streams")
        result = {
            "name": self.name,
            "file": self.file_paths[0]
            if len(self.file_paths) == 1
            else self.file_paths,
            "variables": [
                {
                    "file": variable.file,
                    "model": variable.model,
                    **(
                        {"levels": variable.levels}
                        if variable.levels is not None
                        else {}
                    ),
                }
                for variable in self.variables
            ],
        }
        defaults = {
            "kind": "grid",
            "format": "",
            "taxmode": "cycle",
            "tintalgo": "nearest",
            "mapalgo": "consd",
            "cadence": "series",
            "time_label": "auto",
            "dtlimit": 1500000000,
            "yearFirst": 0,
            "yearLast": 0,
            "yearAlign": 0,
            "offset": 0,
            "meshfile": "",
            "input_gridspec_file": "",
            "geometry_reconstruction": "none",
            "lev_dimname": "lev",
            "time_var": "time",
            "lon_var": "lon",
            "lat_var": "lat",
            "longitude_variable": "",
            "latitude_variable": "",
            "time_units": "",
            "calendar": "",
            "data_model": "auto",
            "refresh_interval_seconds": 0,
            "use_local_time": False,
        }
        for key, default in defaults.items():
            value = getattr(self, key)
            if value != default or (key == "mapalgo" and self.kind == "point"):
                result[key] = value
        return result


class _GridCoordinateOverflow(ValueError):
    """Preserve first-error ordering while Pydantic validates later fields."""


class _GridValidation(BaseModel):
    model_config = ConfigDict(strict=True, extra="forbid")

    grid_name: str
    nx: StrictInt
    ny: StrictInt
    nz: StrictInt
    lon_min: StrictInt | StrictFloat
    lon_max: StrictInt | StrictFloat
    lat_min: StrictInt | StrictFloat
    lat_max: StrictInt | StrictFloat

    @field_validator("grid_name", mode="before")
    @classmethod
    def validate_grid_name(cls, value: Any) -> str:
        return _validate_string(value, "driver.grid.grid_name", allow_empty=True)

    @field_validator("nx", "ny", "nz", mode="before")
    @classmethod
    def validate_dimension(cls, value: Any, info: ValidationInfo) -> int:
        value = _validate_integer(value, f"driver.grid.{info.field_name}")
        if value < 1:
            raise ValueError(f"driver.grid.{info.field_name} must be >= 1")
        return value

    @field_validator("lon_min", "lon_max", "lat_min", "lat_max", mode="before")
    @classmethod
    def validate_coordinate(cls, value: Any, info: ValidationInfo) -> Any:
        try:
            _validate_finite_number(value, f"driver.grid.{info.field_name}")
        except OverflowError as error:
            raise _GridCoordinateOverflow(str(error)) from error
        return value

    @model_validator(mode="after")
    def validate_bounds(self) -> _GridValidation:
        if self.lon_min >= self.lon_max:
            raise ValueError("driver.grid.lon_min must be less than lon_max")
        if self.lat_min >= self.lat_max:
            raise ValueError("driver.grid.lat_min must be less than lat_max")
        if self.lat_min < -90 or self.lat_max > 90:
            raise ValueError("driver.grid latitude bounds must be within [-90, 90]")
        return self


@dataclass
class GridConfig:
    grid_name: str = ""
    nx: int = 4
    ny: int = 4
    nz: int = 1
    lon_min: float = -135.0
    lon_max: float = 135.0
    lat_min: float = -67.5
    lat_max: float = 67.5

    def validate(self) -> None:
        try:
            _GridValidation.model_validate({
                key: getattr(self, key)
                for key in (
                    "grid_name",
                    "nx",
                    "ny",
                    "nz",
                    "lon_min",
                    "lon_max",
                    "lat_min",
                    "lat_max",
                )
            })
        except ValidationError as error:
            first = error.errors(include_url=False)[0]
            cause = first.get("ctx", {}).get("error")
            if isinstance(cause, _GridCoordinateOverflow) and isinstance(
                cause.__cause__, OverflowError
            ):
                raise cause.__cause__ from error
            if isinstance(cause, ValueError):
                raise cause from error
            raise ValueError(
                f"driver.grid.{'.'.join(map(str, first['loc']))}: {first['msg']}"
            ) from error

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "driver.grid"
    ) -> GridConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {
                "grid_name",
                "nx",
                "ny",
                "nz",
                "lon_min",
                "lon_max",
                "lat_min",
                "lat_max",
            },
            where,
        )
        result = cls(**values)
        result.validate()
        return result


@dataclass
class DriverConfig:
    start_time: str = "2020-01-01T00:00:00"
    end_time: str = "2020-01-02T00:00:00"
    timestep_seconds: int = 3600
    log_file: str | None = None
    gridspec_file: str | None = None
    longitude_variable: str = ""
    latitude_variable: str = ""
    geometry_reconstruction: str = "none"

    earthaccess_helper: str | None = None
    grid: GridConfig = field(default_factory=GridConfig)
    stacking_refresh_interval_seconds: int = 0
    amio_worker_threads: int = 1
    amio_staging_buffer_count: int = 8
    amio_staging_buffer_capacity_bytes: int = 33554432
    amio_prefetch_depth: int = 2

    def validate(self) -> None:
        for key in ("start_time", "end_time"):
            _validate_string(getattr(self, key), f"driver.{key}")
        try:
            start = datetime.fromisoformat(self.start_time.replace("Z", "+00:00"))
            end = datetime.fromisoformat(self.end_time.replace("Z", "+00:00"))
        except ValueError as error:
            raise ValueError(
                "driver start_time and end_time must be ISO 8601 timestamps"
            ) from error
        try:
            if end <= start:
                raise ValueError("driver.end_time must be after start_time")
        except TypeError as error:
            raise ValueError(
                "driver start_time and end_time must use compatible time zones"
            ) from error
        _validate_integer(self.timestep_seconds, "driver.timestep_seconds")
        if self.timestep_seconds < 1:
            raise ValueError("driver.timestep_seconds must be >= 1")
        if self.log_file is not None:
            _validate_string(self.log_file, "driver.log_file")
        if self.gridspec_file is not None:
            _validate_string(self.gridspec_file, "driver.gridspec_file")
        for key in ("longitude_variable", "latitude_variable"):
            _validate_string(getattr(self, key), f"driver.{key}", allow_empty=True)
        _validate_string(self.geometry_reconstruction, "driver.geometry_reconstruction")
        if self.geometry_reconstruction not in {
            value.value for value in GeometryReconstruction
        }:
            raise ValueError(
                f"Invalid driver.geometry_reconstruction: {self.geometry_reconstruction}"
            )

        if self.earthaccess_helper is not None:
            _validate_string(self.earthaccess_helper, "driver.earthaccess_helper")
        self.grid.validate()
        _validate_integer(
            self.stacking_refresh_interval_seconds,
            "driver.stacking_refresh_interval_seconds",
        )
        if self.stacking_refresh_interval_seconds < 0:
            raise ValueError(
                "driver.stacking_refresh_interval_seconds must be non-negative"
            )
        if (
            self.stacking_refresh_interval_seconds
            and self.stacking_refresh_interval_seconds % self.timestep_seconds
        ):
            raise ValueError(
                "driver.stacking_refresh_interval_seconds must be a multiple "
                "of timestep_seconds"
            )
        for key in (
            "amio_worker_threads",
            "amio_staging_buffer_count",
            "amio_staging_buffer_capacity_bytes",
            "amio_prefetch_depth",
        ):
            _validate_integer(getattr(self, key), f"driver.{key}")
            if getattr(self, key) < 1:
                raise ValueError(f"driver.{key} must be >= 1")

    @classmethod
    def from_dict(cls, data: Mapping[str, Any], where: str = "driver") -> DriverConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {
                "start_time",
                "end_time",
                "timestep_seconds",
                "log_file",
                "gridspec_file",
                "longitude_variable",
                "latitude_variable",
                "geometry_reconstruction",
                "earthaccess_helper",
                "grid",
                "stacking_refresh_interval_seconds",
                "amio_worker_threads",
                "amio_staging_buffer_count",
                "amio_staging_buffer_capacity_bytes",
                "amio_prefetch_depth",
            },
            where,
        )
        args = dict(values)
        args["grid"] = GridConfig.from_dict(values.get("grid", {}), f"{where}.grid")
        result = cls(**args)
        result.validate()
        return result


@dataclass
class OutputFieldConfig:
    name: str
    attributes: dict[str, str] = field(default_factory=dict)

    def validate(self) -> None:
        _validate_string(self.name, "output field name")
        _validate_string_mapping(self.attributes, "output field attributes")

    @classmethod
    def from_dict(cls, data: Any, where: str = "output field") -> OutputFieldConfig:
        if isinstance(data, str):
            result = cls(name=data)
        else:
            values = _require_mapping(data, where)
            _reject_unknown_keys(values, {"name", "attributes"}, where)
            result = cls(
                name=values.get("name", ""),
                attributes=_validate_string_mapping(
                    values.get("attributes", {}), f"{where}.attributes"
                ),
            )
        try:
            result.validate()
        except ValueError as error:
            raise ValueError(f"{where}: {error}") from error
        return result


@dataclass
class OutputConfig:
    enabled: bool = True
    directory: str = "."
    filename_pattern: str = "cece_output_{YYYY}{MM}{DD}_{HH}{mm}{ss}.nc"
    frequency_steps: int = 1
    include_diagnostics: bool = False
    fields: list[OutputFieldConfig] = field(default_factory=list)
    amio_worker_threads: int | None = None
    amio_staging_buffer_count: int = 2
    amio_staging_buffer_capacity_bytes: int = 67108864
    amio_staging_timeout_ms: int = 60000
    global_attributes: dict[str, str | int | float | bool] = field(default_factory=dict)

    def validate(self) -> None:
        if not isinstance(self.enabled, bool):
            raise ValueError("output.enabled must be a boolean")
        if not isinstance(self.include_diagnostics, bool):
            raise ValueError("output.include_diagnostics must be a boolean")
        _validate_string(self.directory, "output.directory")
        _validate_string(self.filename_pattern, "output.filename_pattern")
        _validate_global_attributes(self.global_attributes, "output.global_attributes")
        _validate_integer(self.frequency_steps, "output.frequency_steps")
        if self.frequency_steps < 1:
            raise ValueError("output.frequency_steps must be >= 1")
        if not isinstance(self.fields, list) or any(
            not isinstance(item, OutputFieldConfig) for item in self.fields
        ):
            raise ValueError("output.fields must contain OutputFieldConfig objects")
        for field_config in self.fields:
            field_config.validate()
        if self.amio_worker_threads is not None:
            _validate_integer(self.amio_worker_threads, "output.amio_worker_threads")
            if self.amio_worker_threads < 1:
                raise ValueError("output.amio_worker_threads must be >= 1")
        _validate_integer(
            self.amio_staging_buffer_count, "output.amio_staging_buffer_count"
        )
        if not 1 <= self.amio_staging_buffer_count <= 4096:
            raise ValueError("output.amio_staging_buffer_count must be in [1, 4096]")
        _validate_integer(
            self.amio_staging_buffer_capacity_bytes,
            "output.amio_staging_buffer_capacity_bytes",
        )
        if not 1 <= self.amio_staging_buffer_capacity_bytes <= 1073741824:
            raise ValueError(
                "output.amio_staging_buffer_capacity_bytes must be in [1, 1073741824]"
            )
        _validate_integer(
            self.amio_staging_timeout_ms, "output.amio_staging_timeout_ms"
        )
        if not 1 <= self.amio_staging_timeout_ms <= 60000:
            raise ValueError("output.amio_staging_timeout_ms must be in [1, 60000]")

    @classmethod
    def from_dict(cls, data: Mapping[str, Any], where: str = "output") -> OutputConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {
                "enabled",
                "directory",
                "filename_pattern",
                "frequency_steps",
                "include_diagnostics",
                "fields",
                "amio_worker_threads",
                "amio_staging_buffer_count",
                "amio_staging_buffer_capacity_bytes",
                "amio_staging_timeout_ms",
                "global_attributes",
            },
            where,
        )
        raw_fields = values.get("fields", [])
        if not isinstance(raw_fields, list):
            raise ValueError(f"{where}.fields must be a list")
        result = cls(
            enabled=values.get("enabled", True),
            directory=values.get("directory", "."),
            filename_pattern=values.get(
                "filename_pattern", "cece_output_{YYYY}{MM}{DD}_{HH}{mm}{ss}.nc"
            ),
            frequency_steps=values.get("frequency_steps", 1),
            include_diagnostics=values.get("include_diagnostics", False),
            fields=[
                OutputFieldConfig.from_dict(item, f"{where}.fields[{index}]")
                for index, item in enumerate(raw_fields)
            ],
            amio_worker_threads=values.get("amio_worker_threads"),
            amio_staging_buffer_count=values.get("amio_staging_buffer_count", 2),
            amio_staging_buffer_capacity_bytes=values.get(
                "amio_staging_buffer_capacity_bytes", 67108864
            ),
            amio_staging_timeout_ms=values.get("amio_staging_timeout_ms", 60000),
            global_attributes=_validate_global_attributes(
                values.get("global_attributes", {}), f"{where}.global_attributes"
            ),
        )
        result.validate()
        return result


@dataclass
class DiagnosticsConfig:
    output_interval_seconds: int = 0
    # Deprecated alias for output_interval_seconds, kept so configs written
    # before the rename still validate. None means the alias was absent.
    # When both keys are present the canonical one wins, matching the C++
    # parser.
    output_interval: int | None = None
    grid_type: str = "native"
    grid_file: str = ""
    nx: int = 0
    ny: int = 0
    variables: list[str] = field(default_factory=list)
    sequence_form: bool = False

    def validate(self) -> None:
        _validate_string(self.grid_type, "diagnostics.grid_type")
        _validate_integer(
            self.output_interval_seconds, "diagnostics.output_interval_seconds"
        )
        if self.output_interval_seconds < 0:
            raise ValueError("diagnostics.output_interval_seconds must be non-negative")
        if self.output_interval is not None:
            _validate_integer(self.output_interval, "diagnostics.output_interval")
            if self.output_interval < 0:
                raise ValueError("diagnostics.output_interval must be non-negative")
        if self.grid_type not in {"native", "gaussian", "mesh"}:
            raise ValueError(f"Invalid diagnostics.grid_type: {self.grid_type}")
        _validate_string(self.grid_file, "diagnostics.grid_file", allow_empty=True)
        _validate_integer(self.nx, "diagnostics.nx")
        _validate_integer(self.ny, "diagnostics.ny")
        if self.nx < 0 or self.ny < 0:
            raise ValueError("diagnostics.nx and ny must be non-negative")
        if self.grid_type == "mesh" and not self.grid_file:
            raise ValueError(
                "diagnostics.grid_file is required when grid_type is 'mesh'"
            )
        _validate_string_list(self.variables, "diagnostics.variables")

    @classmethod
    def from_value(cls, data: Any, where: str = "diagnostics") -> DiagnosticsConfig:
        if isinstance(data, list):
            result = cls(
                variables=_validate_string_list(data, where), sequence_form=True
            )
        else:
            values = _require_mapping(data, where)
            _reject_unknown_keys(
                values,
                {
                    "output_interval",
                    "output_interval_seconds",
                    "grid_type",
                    "grid_file",
                    "nx",
                    "ny",
                    "variables",
                },
                where,
            )
            alias = values.get("output_interval")
            canonical = values.get("output_interval_seconds")
            if canonical is None:
                canonical = alias if alias is not None else 0
            result = cls(
                output_interval_seconds=canonical,
                output_interval=alias,
                grid_type=values.get("grid_type", "native"),
                grid_file=values.get("grid_file", ""),
                nx=values.get("nx", 0),
                ny=values.get("ny", 0),
                variables=_validate_string_list(
                    values.get("variables", []), f"{where}.variables"
                ),
            )
        result.validate()
        return result


@dataclass
class NuopcFieldSpec:
    """
    One field CECE advertises to a NUOPC host component.

    Parameters
    ----------
    standard_name : str
        Coupling-framework standard name. Required, non-empty, and must not
        contain ``'/'``.
    units : str, optional
        Units string. Empty means the framework's canonical units are used.
        Default is ``""``.
    name : str, optional
        State item name. Empty means the species or input key names the field.
        Default is ``""``.
    """

    standard_name: str = ""
    units: str = ""
    name: str = ""

    def validate(self, where: str) -> None:
        _validate_string(self.standard_name, f"{where}.standard_name")
        if "/" in self.standard_name:
            raise ValueError(
                f"{where}.standard_name: 'standard_name' and 'name' must not contain '/'"
            )
        _validate_string(self.units, f"{where}.units", allow_empty=True)
        _validate_string(self.name, f"{where}.name", allow_empty=True)
        if "/" in self.name:
            raise ValueError(
                f"{where}.name: 'standard_name' and 'name' must not contain '/'"
            )

    @classmethod
    def from_value(cls, data: Any, where: str) -> NuopcFieldSpec:
        values = _require_mapping(data, where)
        for key in values:
            if key not in {"standard_name", "units", "name"}:
                raise ValueError(f"{where}: unknown attribute {key!r}")
        for key, item in values.items():
            _validate_string(item, f"{where}.{key}", allow_empty=key != "standard_name")
        result = cls(
            standard_name=values.get("standard_name", ""),
            units=values.get("units", ""),
            name=values.get("name", ""),
        )
        result.validate(where)
        return result


@dataclass
class NuopcConfig:
    """
    Parsed contents of the optional top-level ``nuopc:`` config section.

    Both field maps are kept sorted alphabetically by key so every rank
    advertises fields in identical order regardless of YAML document order.
    An absent or empty section leaves both maps empty, which means zero
    advertised fields and unchanged standalone behavior.

    Parameters
    ----------
    export_fields : dict
        Mapping of emission species name to ``NuopcFieldSpec``, sorted by key.
    import_fields : dict
        Mapping of host-provided input name to ``NuopcFieldSpec``, sorted by key.
    """

    export_fields: dict[str, NuopcFieldSpec] = field(default_factory=dict)
    import_fields: dict[str, NuopcFieldSpec] = field(default_factory=dict)

    def validate(self) -> None:
        for name, spec in self.export_fields.items():
            spec.validate("nuopc.export_fields." + name)
        for name, spec in self.import_fields.items():
            spec.validate("nuopc.import_fields." + name)

    @classmethod
    def from_value(
        cls,
        data: Any,
        species_keys: set[str],
        input_keys: set[str],
        where: str = "nuopc",
        fire_enabled: bool = False,
    ) -> NuopcConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(values, {"export_fields", "import_fields"}, where)

        def parse_map(
            node: Any,
            section: str,
            valid_keys: set[str],
            key_kind: str,
            allow_fire_exports: bool = False,
        ):
            result: dict[str, NuopcFieldSpec] = {}
            if node is None:
                return result
            mapping = _require_mapping(node, f"{where}.{section}")
            for key, item in mapping.items():
                _validate_string(key, f"{where}.{section} key")
                if key not in valid_keys and not (
                    allow_fire_exports and key.startswith("FIRE_")
                ):
                    raise ValueError(
                        f"{where}.{section}: {key!r} is not a configured {key_kind}."
                    )
                result[key] = NuopcFieldSpec.from_value(
                    item, f"{where}.{section}.{key}"
                )
            return dict(sorted(result.items()))

        return cls(
            export_fields=parse_map(
                values.get("export_fields"),
                "export_fields",
                species_keys,
                "emission species",
                allow_fire_exports=fire_enabled,
            ),
            import_fields=parse_map(
                values.get("import_fields"),
                "import_fields",
                input_keys,
                "meteorology/scale-factor/mask input",
            ),
        )

    def to_value(self) -> dict:
        """Serialize to a dictionary, omitting empty sections and optional attributes.

        Returns an empty dict when nothing is advertised, so callers can treat
        an absent and an empty ``nuopc:`` section identically.
        """
        result: dict[str, dict] = {}
        for section, fields in (
            ("export_fields", self.export_fields),
            ("import_fields", self.import_fields),
        ):
            if fields:
                result[section] = {
                    name: {
                        "standard_name": spec.standard_name,
                        **({"units": spec.units} if spec.units else {}),
                        **({"name": spec.name} if spec.name else {}),
                    }
                    for name, spec in fields.items()
                }
        return result


@dataclass
class VerticalGridConfig:
    type: str = "none"
    ak_field: str = "hyam"
    bk_field: str = "hybm"
    p_surf_field: str = "ps"
    z_field: str = "height"
    pbl_field: str = "hpbl"

    def validate(self) -> None:
        _validate_string(self.type, "vertical_grid.type")
        if self.type not in {"fv3", "mpas", "wrf", "none"}:
            raise ValueError(f"Invalid vertical_grid type: {self.type}")
        for key in ("ak_field", "bk_field", "p_surf_field", "z_field", "pbl_field"):
            _validate_string(getattr(self, key), f"vertical_grid.{key}")

    @classmethod
    def from_dict(
        cls, data: Mapping[str, Any], where: str = "vertical_grid"
    ) -> VerticalGridConfig:
        values = _require_mapping(data, where)
        _reject_unknown_keys(
            values,
            {"type", "ak_field", "bk_field", "p_surf_field", "z_field", "pbl_field"},
            where,
        )
        result = cls(**values)
        result.validate()
        return result


class ValidationResult:
    """
    Result of configuration validation.

    Attributes
    ----------
    is_valid : bool
        ``True`` if validation passed with no errors.
    errors : list of str
        List of validation error messages. Empty if valid.

    Examples
    --------
    >>> result = config.validate()
    >>> if not result.is_valid:
    ...     for err in result.errors:
    ...         print(err)
    """

    def __init__(
        self,
        is_valid: bool = True,
        errors: list[str] | None = None,
        warnings: list[str] | None = None,
    ) -> None:
        """
        Initialize validation result.

        Parameters
        ----------
        is_valid : bool, optional
            Whether validation passed. Default is ``True``.
        errors : list of str or None, optional
            List of error messages. Default is ``None`` (empty list).
        warnings : list of str or None, optional
            List of non-fatal advisories. They never flip ``is_valid`` and
            never fail ``from_dict``; they surface likely-stale config for a
            human to look at. Default is ``None`` (empty list).
        """
        self.is_valid = is_valid
        self.errors = errors or []
        self.warnings = warnings or []

    def __bool__(self) -> bool:
        """Return ``True`` if validation passed."""
        return self.is_valid

    def __str__(self) -> str:
        """Return a human-readable summary of the validation result."""
        parts: list[str] = []
        if self.is_valid:
            parts.append("Validation passed")
        else:
            parts.append(
                "Validation failed:\n" + "\n".join(f"  - {e}" for e in self.errors)
            )
        if self.warnings:
            parts.append("Warnings:\n" + "\n".join(f"  - {w}" for w in self.warnings))
        return "\n".join(parts)


class CeceConfig:
    """
    Top-level configuration for CECE computations.

    Manages species definitions, physics scheme registrations, data stream
    configurations, and temporal cycle definitions. Supports construction
    from dictionaries or YAML strings, validation, and serialization.

    Parameters
    ----------
    config_dict : dict or None, optional
        Initial configuration data. If provided, the configuration is
        populated from this dictionary. Default is ``None``.

    Attributes
    ----------
    species : dict
        Mapping of species names to lists of ``EmissionLayer`` objects.
    physics_schemes : list of PhysicsSchemeConfig
        Registered physics scheme configurations.
    cece_data : dict
        Data stream configuration with a ``"streams"`` key.
    vertical_config : VerticalDistributionConfig
        Default vertical distribution configuration.

    Examples
    --------
    >>> config = CeceConfig()
    >>> config.add_species("CO", [EmissionLayer(field_name="CO_ANTHRO")])
    >>> result = config.validate()
    >>> print(result)
    Validation passed
    """

    def __init__(self, config_dict: dict | None = None) -> None:
        """
        Initialize configuration.

        Parameters
        ----------
        config_dict : dict or None, optional
            Dictionary with configuration data to populate from.
            Default is ``None``.
        """
        self._species: dict[str, list[EmissionLayer]] = {}
        self._physics_schemes: list[PhysicsSchemeConfig] = []
        self._cece_data: dict[str, Any] = {"streams": [], "debug_level": 0}
        self._vertical_config = VerticalDistributionConfig()
        self._vertical_grid_config = VerticalGridConfig()
        self._vertical_grid_defined = False
        self._driver_config: DriverConfig | None = None
        self._output_config: OutputConfig | None = None
        self._diagnostics_config: DiagnosticsConfig | None = None
        self._meteorology: dict[str, str] = {}
        self._scale_factors: dict[str, str] = {}
        self._masks: dict[str, str] = {}
        self._met_registry: dict[str, list[str]] = {}
        self._temporal_cycles: dict[str, list] = {}
        self._grid: dict[str, Any] = {}
        self._temporal_profiles: dict[str, list] = {}
        self._local_time = LocalTimeConfig()
        self._nuopc = NuopcConfig()

        if config_dict is not None:
            self._from_dict(config_dict)

    def add_species(self, name: str, layers: list[EmissionLayer]) -> None:
        """
        Add a species with its emission layers.

        Parameters
        ----------
        name : str
            Species name (e.g., ``"CO"``, ``"NO2"``).
        layers : list of EmissionLayer
            Emission layers contributing to this species.

        Raises
        ------
        ValueError
            If ``name`` is empty or any layer fails validation.
        TypeError
            If ``layers`` is not a list or contains a non-EmissionLayer item.
        """
        _validate_string(name, "species name")
        if not isinstance(layers, list):
            raise TypeError("layers must be a list")
        for layer in layers:
            if not isinstance(layer, EmissionLayer):
                raise TypeError("All layers must be EmissionLayer objects")
            layer.validate()
        self._species[name] = layers

    def add_physics_scheme(
        self,
        name: str,
        language: str = "cpp",
        options: dict[str, Any] | None = None,
    ) -> None:
        """
        Register a physics scheme.

        Parameters
        ----------
        name : str
            Scheme name (e.g., ``"megan"``, ``"dust"``).
        language : str, optional
            Implementation language. One of ``"cpp"``, ``"fortran"``,
            ``"python"``. Default is ``"cpp"``.
        options : dict or None, optional
            Scheme-specific options. Default is ``None``.

        Raises
        ------
        ValueError
            If ``name`` is empty or ``language`` is not recognized.
        """
        scheme = PhysicsSchemeConfig(name, language, {} if options is None else options)
        scheme.validate()
        self._physics_schemes.append(scheme)

    def add_data_stream(
        self,
        name: str,
        file_paths: str | list[str],
        variables: dict[str, str] | list[DataVariableConfig] | None = None,
        kind: str = "grid",
        format: str = "",
        taxmode: str = "cycle",
        tintalgo: str = "nearest",
        mapalgo: str | None = None,
        cadence: str = "series",
        time_label: str = "auto",
        **stream_options: Any,
    ) -> None:
        """
        Configure a TIDE data stream.

        Parameters
        ----------
        name : str
            Stream identifier.
        file_paths : list of str
            Paths to data files.
        variables : dict or list, optional
            Mapping of file variable names to model variable names, or a list
            of ``DataVariableConfig`` objects. If omitted or empty, the stream
            name is mapped to itself.
        kind : str, optional
            Stream kind. One of ``"grid"`` or ``"point"``. Default is ``"grid"``.
        format : str, optional
            Stream format. Required if kind is ``"point"``, forbidden otherwise. Default is empty string.
        taxmode : str, optional
            Behavior outside the file's coverage. One of ``"cycle"``,
            ``"extend"``, or ``"limit"``. Default is ``"cycle"``.
        tintalgo : str, optional
            Time interpolation algorithm. One of ``"linear"`` or
            ``"nearest"``. Default is ``"nearest"``.
        mapalgo : str, optional
            Spatial mapping algorithm. One of ``"bilinear"``, ``"consd"``,
            ``"nn"``, or ``"passthrough"``
            (skip regridding when data is already on the model grid).
            The default is ``"consd"`` for grid
            streams and ``"passthrough"`` for point streams; no other value is
            allowed for point streams.
        cadence : str, optional
            How file records are addressed: ``"series"``, ``"daily"``,
            ``"monthly"``, ``"hourly"``, ``"weekly"``, or ``"stepwise"``
            (alias ``"step"``).
            Default is ``"series"``.
        time_label : str, optional
            Position of each time coordinate relative to the validity interval
            associated with its data. One of ``"auto"``, ``"start"``,
            ``"center"``, or ``"end"``. Default is ``"auto"``.

        Raises
        ------
        ValueError
            If parameters fail validation.
        """
        if isinstance(file_paths, str):
            file_paths = [file_paths]
        if isinstance(variables, Mapping):
            variables = [
                DataVariableConfig(file=key, model=value)
                for key, value in variables.items()
            ]
        elif variables is None:
            variables = []
        if any(not isinstance(item, DataVariableConfig) for item in variables):
            raise ValueError("variables must contain DataVariableConfig objects")
        if not variables:
            variables = [DataVariableConfig(file=name, model=name)]
        allowed_options = {
            "dtlimit",
            "yearFirst",
            "yearLast",
            "yearAlign",
            "offset",
            "meshfile",
            "input_gridspec_file",
            "geometry_reconstruction",
            "lev_dimname",
            "time_var",
            "lon_var",
            "lat_var",
            "longitude_variable",
            "latitude_variable",
            "time_units",
            "calendar",
            "data_model",
            "refresh_interval_seconds",
            "use_local_time",
        }
        unknown_options = set(stream_options) - allowed_options
        if unknown_options:
            raise ValueError(f"Unknown data stream option: {min(unknown_options)}")
        stream = DataStreamConfig(
            name=name,
            file_paths=file_paths,
            variables=variables,
            kind=kind,
            format=format,
            taxmode=taxmode,
            tintalgo=tintalgo,
            mapalgo=mapalgo,
            cadence=cadence,
            time_label=time_label,
            **stream_options,
        )
        stream.validate()
        self._cece_data["streams"].append(stream)

    def add_temporal_cycle(self, name: str, factors: list) -> None:
        """
        Add a temporal cycle (diurnal, weekly, or seasonal).

        Parameters
        ----------
        name : str
            Cycle name referenced by emission layers.
        factors : list of int or float
            Scaling factors for each time step in the cycle.

        Raises
        ------
        ValueError
            If ``name`` is empty, ``factors`` is empty, or any factor is
            negative.
        TypeError
            If ``factors`` is not a list.
        """
        _validate_string(name, "cycle name")
        _validate_temporal_factors(factors)
        self._temporal_cycles[name] = factors

    def add_temporal_profile(self, name: str, factors: list[float]) -> None:
        _validate_string(name, "temporal profile name")
        _validate_temporal_factors(factors)
        self._temporal_profiles[name] = factors

    def _local_time_disabled_errors(self) -> list[str]:
        errors = [
            f"species.{species_name}[{index}]: use_local_time is set "
            "but local_time.enabled is false; enable the local_time "
            "section or remove use_local_time from the layer"
            for species_name, layers in self._species.items()
            for index, layer in enumerate(layers)
            if layer.use_local_time is True
        ]
        errors.extend(
            f"cece_data.streams[{index}]: use_local_time is set "
            "but local_time.enabled is false; enable the local_time "
            "section or remove use_local_time from the stream"
            for index, stream in enumerate(self._cece_data.get("streams", []))
            if stream.use_local_time is True
        )
        return errors

    def validate(self) -> ValidationResult:  # noqa: C901
        """
        Validate the entire configuration.

        Checks all species layers, physics schemes, data streams, and
        temporal cycles for consistency and correctness.

        Returns
        -------
        ValidationResult
            Result object with ``is_valid`` flag and list of error messages.

        Examples
        --------
        >>> result = config.validate()
        >>> if not result:
        ...     print(result)
        """
        errors: list[str] = []

        def capture(where: str, validator: Any) -> None:
            try:
                validator()
            except (TypeError, ValueError) as error:
                errors.append(f"{where}: {error}")

        # Validate species
        for name, layers in self._species.items():
            if not name:
                errors.append("Species name cannot be empty")
            for index, layer in enumerate(layers):
                capture(f"species.{name}[{index}]", layer.validate)

        # Validate physics schemes
        for index, scheme in enumerate(self._physics_schemes):
            capture(f"physics_schemes[{index}]", scheme.validate)
        if sum(scheme.name == "fire" for scheme in self._physics_schemes) > 1:
            errors.append(
                "physics_schemes: duplicate fire contributions may overlap; configure one fire contribution"
            )

        # Validate data streams
        for index, stream in enumerate(self._cece_data.get("streams", [])):
            capture(f"cece_data.streams[{index}]", stream.validate)

        for key, mapping in (
            ("meteorology", self._meteorology),
            ("scale_factors", self._scale_factors),
            ("masks", self._masks),
        ):
            capture(
                key,
                lambda mapping=mapping, key=key: _validate_string_mapping(mapping, key),
            )
        for name, aliases in self._met_registry.items():
            if not name:
                errors.append("met_registry keys cannot be empty")
            capture(
                f"met_registry.{name}",
                lambda aliases=aliases: _validate_string_list(aliases, "aliases"),
            )

        debug_level = self._cece_data.get("debug_level", 0)
        capture(
            "cece_data.debug_level",
            lambda: _validate_integer(debug_level, "debug_level"),
        )
        if (
            isinstance(debug_level, int)
            and not isinstance(debug_level, bool)
            and debug_level < 0
        ):
            errors.append("cece_data.debug_level must be non-negative")
        if self._driver_config is not None:
            capture("driver", self._driver_config.validate)
        if self._output_config is not None:
            capture("output", self._output_config.validate)
        if self._diagnostics_config is not None:
            capture("diagnostics", self._diagnostics_config.validate)
        if self._vertical_grid_defined:
            capture("vertical_grid", self._vertical_grid_config.validate)
        capture("local_time", self._local_time.validate)
        capture("nuopc", self._nuopc.validate)
        if self._local_time.enabled is not True:
            errors.extend(self._local_time_disabled_errors())

        # Validate temporal cycles
        for section, cycles in (
            ("temporal_cycles", self._temporal_cycles),
            ("temporal_profiles", self._temporal_profiles),
        ):
            for name, factors in cycles.items():
                if not name:
                    errors.append(f"{section} name cannot be empty")
                capture(
                    f"{section}.{name}",
                    lambda factors=factors: _validate_temporal_factors(factors),
                )

        errors.extend(self._temporal_cycle_reference_errors())

        diag_errors, diag_warnings = self._diagnostics_surface_checks()
        errors.extend(diag_errors)

        return ValidationResult(
            is_valid=len(errors) == 0, errors=errors, warnings=diag_warnings
        )

    def _temporal_cycle_reference_errors(self) -> list[str]:
        """Species-layer temporal cycle references against defined cycles.

        Returns the error strings; they are appended to the aggregate list by
        ``validate`` so the per-section ``capture`` helper stays local there.
        """
        errors: list[str] = []
        available_cycles = set(self._temporal_cycles) | set(self._temporal_profiles)
        expected_lengths = {
            "diurnal_cycle": 24,
            "weekly_cycle": 7,
            "seasonal_cycle": 12,
        }
        for species_name, layers in self._species.items():
            for index, layer in enumerate(layers):
                for attribute, expected_length in expected_lengths.items():
                    cycle_name = getattr(layer, attribute)
                    if cycle_name is None:
                        continue
                    if not isinstance(cycle_name, str) or not cycle_name:
                        continue
                    if cycle_name not in available_cycles:
                        errors.append(
                            f"species.{species_name}[{index}].{attribute} references "
                            f"undefined cycle {cycle_name!r}"
                        )
                        continue
                    factors = self._temporal_cycles.get(
                        cycle_name, self._temporal_profiles.get(cycle_name, [])
                    )
                    if len(factors) != expected_length:
                        errors.append(
                            f"{attribute} {cycle_name!r} must have "
                            f"{expected_length} factors; "
                            f"got {len(factors)}"
                        )
        return errors

    def _diagnostics_surface_checks(self) -> tuple[list[str], list[str]]:
        """Cross-section rules for the diagnostics publication surface.

        Mirrors the C++ parser: the checks only run when the channel is live
        (``output.include_diagnostics`` true), so a dormant block stays inert
        and existing configs keep loading unchanged. Returns ``(errors,
        warnings)``; warnings never fail validation.
        """
        errors: list[str] = []
        warnings: list[str] = []
        diagnostics = self._diagnostics_config
        output = self._output_config
        driver = self._driver_config
        if diagnostics is None or output is None:
            return errors, warnings
        if not output.include_diagnostics:
            # Dormant block: advisory only. Species names here were valid
            # before the diagnostics surface existed and would be rejected
            # the moment the channel is enabled.
            for name in diagnostics.variables:
                if name in self._species:
                    warnings.append(
                        f"diagnostics:variables entry '{name}' names a declared "
                        "species; enabling output.include_diagnostics would "
                        "reject it (the list filters scheme diagnostics, not "
                        "species emissions)."
                    )
            return errors, warnings
        interval = diagnostics.output_interval_seconds
        timestep = driver.timestep_seconds if driver is not None else 0
        if interval > 0 and timestep >= 1 and interval % timestep != 0:
            errors.append(
                f"diagnostics.output_interval_seconds ({interval}) must be a "
                f"multiple of driver.timestep_seconds ({timestep})."
            )
        for name in diagnostics.variables:
            if name in _WRITER_MANAGED_NAMES:
                errors.append(
                    f"diagnostics:variables entry '{name}' collides with a "
                    "reserved coordinate variable name."
                )
            elif name in self._species:
                errors.append(
                    f"diagnostics:variables entry '{name}' collides with a "
                    "declared species name."
                )
        return errors, warnings

    def to_yaml(self) -> str:
        """
        Serialize configuration to a YAML string.

        Returns
        -------
        str
            YAML representation of the configuration.

        Raises
        ------
        ImportError
            If PyYAML is not installed.
        """
        try:
            import yaml
        except ImportError:
            raise ImportError(
                "PyYAML is required for YAML serialization. Install with: pip install pyyaml"
            )

        config_dict = self.to_dict()
        return yaml.dump(config_dict, default_flow_style=False, sort_keys=False)

    def to_dict(self) -> dict:
        """
        Serialize configuration to a Python dictionary.

        Returns
        -------
        dict
            Dictionary representation of the full configuration, suitable
            for YAML serialization or ``from_dict`` round-tripping.
        """
        result: dict[str, Any] = {
            "species": {
                name: [
                    {
                        "field": layer.field_name,
                        "operation": layer.operation,
                        "scale": layer.scale,
                        "hierarchy": layer.hierarchy,
                        "category": layer.category,
                        "mask": layer.masks,
                        "scale_fields": layer.scale_fields,
                        "diurnal_cycle": layer.diurnal_cycle,
                        "weekly_cycle": layer.weekly_cycle,
                        "seasonal_cycle": layer.seasonal_cycle,
                        "vdist": {
                            "method": layer.vdist.method,
                            "layer_start": layer.vdist.layer_start,
                            "layer_end": layer.vdist.layer_end,
                            "p_start": layer.vdist.p_start,
                            "p_end": layer.vdist.p_end,
                            "h_start": layer.vdist.h_start,
                            "h_end": layer.vdist.h_end,
                        },
                        **({"use_local_time": True} if layer.use_local_time else {}),
                    }
                    for layer in layers
                ]
                for name, layers in self._species.items()
            },
            "physics_schemes": [
                {
                    "name": scheme.name,
                    "language": scheme.language,
                    "options": scheme.options,
                    "refresh_interval_seconds": scheme.refresh_interval_seconds,
                }
                for scheme in self._physics_schemes
            ],
            "cece_data": {
                "streams": [
                    stream.to_dict() for stream in self._cece_data.get("streams", [])
                ]
            },
            "temporal_cycles": self._temporal_cycles,
        }
        if self._local_time.enabled or self._local_time.grid_file is not None:
            result["local_time"] = {"enabled": self._local_time.enabled}
            if self._local_time.grid_file is not None:
                result["local_time"]["grid_file"] = self._local_time.grid_file
        if self._cece_data.get("debug_level", 0):
            result["cece_data"]["debug_level"] = self._cece_data["debug_level"]
        if self._temporal_profiles:
            result["temporal_profiles"] = self._temporal_profiles
        if self._meteorology:
            result["meteorology"] = self._meteorology
        if self._scale_factors:
            result["scale_factors"] = self._scale_factors
        if self._masks:
            result["masks"] = self._masks
        if self._met_registry:
            result["met_registry"] = self._met_registry
        if self._vertical_grid_defined:
            result["vertical_grid"] = {
                "type": self._vertical_grid_config.type,
                "ak_field": self._vertical_grid_config.ak_field,
                "bk_field": self._vertical_grid_config.bk_field,
                "p_surf_field": self._vertical_grid_config.p_surf_field,
                "z_field": self._vertical_grid_config.z_field,
                "pbl_field": self._vertical_grid_config.pbl_field,
            }
        if self._diagnostics_config is not None:
            diagnostics = self._diagnostics_config
            result["diagnostics"] = (
                diagnostics.variables
                if diagnostics.sequence_form
                else {
                    "output_interval_seconds": diagnostics.output_interval_seconds,
                    **(
                        {"output_interval": diagnostics.output_interval}
                        if diagnostics.output_interval is not None
                        else {}
                    ),
                    "grid_type": diagnostics.grid_type,
                    "grid_file": diagnostics.grid_file,
                    "nx": diagnostics.nx,
                    "ny": diagnostics.ny,
                    "variables": diagnostics.variables,
                }
            )
        if self._output_config is not None:
            output = self._output_config
            result["output"] = {
                "enabled": output.enabled,
                "directory": output.directory,
                "filename_pattern": output.filename_pattern,
                "frequency_steps": output.frequency_steps,
                "include_diagnostics": output.include_diagnostics,
                "fields": [
                    {"name": item.name, "attributes": item.attributes}
                    for item in output.fields
                ],
            }
            if output.global_attributes:
                result["output"]["global_attributes"] = output.global_attributes
            if output.amio_worker_threads is not None:
                result["output"]["amio_worker_threads"] = output.amio_worker_threads
            result["output"]["amio_staging_buffer_count"] = (
                output.amio_staging_buffer_count
            )
            result["output"]["amio_staging_buffer_capacity_bytes"] = (
                output.amio_staging_buffer_capacity_bytes
            )
            result["output"]["amio_staging_timeout_ms"] = output.amio_staging_timeout_ms
        if self._driver_config is not None:
            driver = self._driver_config
            result["driver"] = {
                "start_time": driver.start_time,
                "end_time": driver.end_time,
                "timestep_seconds": driver.timestep_seconds,
                "log_file": driver.log_file,
                "gridspec_file": driver.gridspec_file,
                "longitude_variable": driver.longitude_variable,
                "latitude_variable": driver.latitude_variable,
                "geometry_reconstruction": driver.geometry_reconstruction,
                "earthaccess_helper": driver.earthaccess_helper,
                "grid": {
                    "grid_name": driver.grid.grid_name,
                    "nx": driver.grid.nx,
                    "ny": driver.grid.ny,
                    "nz": driver.grid.nz,
                    "lon_min": driver.grid.lon_min,
                    "lon_max": driver.grid.lon_max,
                    "lat_min": driver.grid.lat_min,
                    "lat_max": driver.grid.lat_max,
                },
                "stacking_refresh_interval_seconds": driver.stacking_refresh_interval_seconds,
                "amio_worker_threads": driver.amio_worker_threads,
                "amio_staging_buffer_count": driver.amio_staging_buffer_count,
                "amio_staging_buffer_capacity_bytes": driver.amio_staging_buffer_capacity_bytes,
                "amio_prefetch_depth": driver.amio_prefetch_depth,
            }
        result.update(self._nuopc_section())
        return result

    def _nuopc_section(self) -> dict:
        """Return the ``nuopc`` entry for serialization, empty when nothing is advertised."""
        value = self._nuopc.to_value()
        return {"nuopc": value} if value else {}

    @classmethod
    def from_dict(cls, config_dict: dict) -> CeceConfig:
        """
        Create a configuration from a dictionary.

        Parameters
        ----------
        config_dict : dict
            Dictionary with configuration data.

        Returns
        -------
        CeceConfig
            New configuration object populated from the dictionary.

        Raises
        ------
        ValueError
            If the dictionary contains invalid configuration data.
        """
        config = cls()
        config._from_dict(config_dict)
        return config

    @classmethod
    def from_yaml(cls, yaml_str: str) -> CeceConfig:
        """
        Create a configuration from a YAML string.

        Parameters
        ----------
        yaml_str : str
            YAML-formatted configuration string.

        Returns
        -------
        CeceConfig
            New configuration object populated from the YAML data.

        Raises
        ------
        ImportError
            If PyYAML is not installed.
        ValueError
            If the YAML string is malformed or does not represent a dict.
        """
        try:
            import yaml
        except ImportError as e:
            raise ImportError(
                "PyYAML is required for YAML parsing. Install with: pip install pyyaml"
            ) from e
        try:
            config_dict = yaml.safe_load(yaml_str)
        except yaml.YAMLError as e:
            raise ValueError(f"Invalid YAML: {e!s}")
        if not isinstance(config_dict, dict):
            raise TypeError("YAML must represent a mapping")
        return cls.from_dict(config_dict)

    def _add_stream_from_dict(self, stream_data: Mapping[str, Any]) -> None:
        name = _validate_string(stream_data.get("name", ""), "earthaccess stream.name")
        short_name = _validate_string(
            stream_data.get("short_name", ""), "earthaccess stream.short_name"
        )
        temporal_start = _validate_string(
            stream_data.get("temporal_start", ""),
            "earthaccess stream.temporal_start",
        )
        temporal_end = _validate_string(
            stream_data.get("temporal_end", ""), "earthaccess stream.temporal_end"
        )
        variable_map = stream_data.get("variables", {})
        if not isinstance(variable_map, Mapping):
            raise ValueError("earthaccess stream.variables must be a mapping")
        bounding_box = stream_data.get("bounding_box")
        if bounding_box is None:
            bounding_box = _bounding_box_from_grid(self._grid)
        elif not isinstance(bounding_box, (list, tuple)) or len(bounding_box) != 4:
            raise ValueError(
                "earthaccess stream.bounding_box must contain west, south, east, north"
            )
        cloud_hosted = stream_data.get("cloud_hosted", True)
        use_virtual = stream_data.get("virtual", False)
        if not isinstance(cloud_hosted, bool) or not isinstance(use_virtual, bool):
            raise ValueError(
                "earthaccess stream cloud_hosted and virtual values must be booleans"
            )
        ea_cfg = EarthAccessStreamConfig(
            name=name,
            short_name=short_name,
            temporal_start=temporal_start,
            temporal_end=temporal_end,
            variable_map=dict(variable_map),
            bounding_box=bounding_box,
            version=stream_data.get("version"),
            cloud_hosted=cloud_hosted,
            daac=stream_data.get("daac"),
            block_size=stream_data.get("block_size"),
            cache_type=stream_data.get("cache_type"),
            use_virtual=use_virtual,
        )
        self._cece_data.setdefault("earthaccess_streams", []).append(ea_cfg)

    def _from_dict(self, config_dict: dict) -> None:  # noqa: C901, PLR0915
        """
        Populate configuration from a dictionary.

        Parameters
        ----------
        config_dict : dict
            Dictionary with species, physics_schemes, cece_data, and
            temporal_cycles keys.
        """
        values = _require_mapping(config_dict, "configuration")
        errors: list[str] = []
        allowed = {
            "species",
            "meteorology",
            "scale_factors",
            "masks",
            "met_registry",
            "temporal_cycles",
            "temporal_profiles",
            "physics_schemes",
            "diagnostics",
            "vertical_grid",
            "cece_data",
            "output",
            "driver",
            "local_time",
            "nuopc",
        }
        try:
            _reject_unknown_keys(values, allowed, "configuration")
        except ValueError as error:
            errors.append(str(error))

        driver_values = values.get("driver", {})
        grid_values = (
            driver_values.get("grid", {}) if isinstance(driver_values, Mapping) else {}
        )
        self._grid = dict(grid_values) if isinstance(grid_values, Mapping) else {}

        def capture(where: str, callback: Any) -> Any:
            try:
                return callback()
            except (TypeError, ValueError) as error:
                errors.append(f"{where}: {error}")
                return None

        if "species" in values:
            species_data = capture(
                "species", lambda: _require_mapping(values["species"], "species")
            )
            if species_data is not None:
                for name, layers_data in species_data.items():
                    name = capture(
                        f"species.{name}",
                        lambda name=name: _validate_string(name, "species name"),
                    )
                    if name is None:
                        continue
                    if not isinstance(layers_data, list):
                        errors.append(f"species.{name} must be a list of layers")
                        continue
                    layers: list[EmissionLayer] = []
                    for index, layer_data in enumerate(layers_data):
                        layer = capture(
                            f"species.{name}[{index}]",
                            lambda layer_data=layer_data, name=name, index=index: (
                                EmissionLayer.from_dict(
                                    layer_data, f"species.{name}[{index}]"
                                )
                            ),
                        )
                        if layer is not None:
                            layers.append(layer)
                    self._species[name] = layers

        for key, attribute in (
            ("meteorology", "_meteorology"),
            ("scale_factors", "_scale_factors"),
            ("masks", "_masks"),
        ):
            if key in values:
                parsed = capture(
                    key, lambda key=key: _validate_string_mapping(values[key], key)
                )
                if parsed is not None:
                    setattr(self, attribute, parsed)

        if "met_registry" in values:
            registry = capture(
                "met_registry",
                lambda: _require_mapping(values["met_registry"], "met_registry"),
            )
            if registry is not None:
                for name, aliases in registry.items():
                    if isinstance(aliases, str):
                        aliases = [aliases]
                    parsed = capture(
                        f"met_registry.{name}",
                        lambda aliases=aliases, name=name: _validate_string_list(
                            aliases, f"met_registry.{name}"
                        ),
                    )
                    if parsed is not None:
                        self._met_registry[name] = parsed

        for key, target in (
            ("temporal_cycles", self._temporal_cycles),
            ("temporal_profiles", self._temporal_profiles),
        ):
            if key in values:
                cycles = capture(
                    key, lambda key=key: _require_mapping(values[key], key)
                )
                if cycles is not None:
                    for name, factors in cycles.items():
                        checked_name = capture(
                            f"{key}.{name}",
                            lambda name=name, key=key: _validate_string(
                                name, f"{key} name"
                            ),
                        )
                        if checked_name is None:
                            continue
                        parsed = capture(
                            f"{key}.{checked_name}",
                            lambda factors=factors: _parse_temporal_factors(factors),
                        )
                        if parsed is not None:
                            target[checked_name] = parsed

        if "physics_schemes" in values:
            schemes = values["physics_schemes"]
            if not isinstance(schemes, list):
                errors.append("physics_schemes must be a list")
            else:
                for index, scheme_data in enumerate(schemes):
                    scheme = capture(
                        f"physics_schemes[{index}]",
                        lambda scheme_data=scheme_data, index=index: (
                            PhysicsSchemeConfig.from_dict(
                                scheme_data, f"physics_schemes[{index}]"
                            )
                        ),
                    )
                    if scheme is not None:
                        self._physics_schemes.append(scheme)

        if "diagnostics" in values:
            self._diagnostics_config = capture(
                "diagnostics",
                lambda: DiagnosticsConfig.from_value(values["diagnostics"]),
            )
        if "vertical_grid" in values:
            vertical = capture(
                "vertical_grid",
                lambda: VerticalGridConfig.from_dict(values["vertical_grid"]),
            )
            if vertical is not None:
                self._vertical_grid_config = vertical
                self._vertical_grid_defined = True

        if "cece_data" in values:
            data = capture(
                "cece_data", lambda: _require_mapping(values["cece_data"], "cece_data")
            )
            if data is not None:
                try:
                    _reject_unknown_keys(
                        data,
                        {"debug_level", "streams", "validate_earthaccess_short_names"},
                        "cece_data",
                    )
                except ValueError as error:
                    errors.append(str(error))
                self._cece_data["debug_level"] = data.get("debug_level", 0)
                capture(
                    "cece_data.debug_level",
                    lambda: _validate_integer(
                        self._cece_data["debug_level"], "cece_data.debug_level"
                    ),
                )
                streams = data.get("streams", [])
                if not isinstance(streams, list):
                    errors.append("cece_data.streams must be a list")
                else:
                    for index, stream_data in enumerate(streams):
                        stream_values = capture(
                            f"cece_data.streams[{index}]",
                            lambda stream_data=stream_data, index=index: (
                                _require_mapping(
                                    stream_data, f"cece_data.streams[{index}]"
                                )
                            ),
                        )
                        if stream_values is None:
                            continue
                        if stream_values.get("source") == "earthaccess":
                            capture(
                                f"cece_data.streams[{index}]",
                                lambda stream_values=stream_values: (
                                    self._add_stream_from_dict(stream_values)
                                ),
                            )
                            continue
                        normalized_stream = dict(stream_values)
                        if (
                            "file_paths" in normalized_stream
                            and "file" not in normalized_stream
                        ):
                            normalized_stream["file"] = normalized_stream.pop(
                                "file_paths"
                            )
                        stream_variables = normalized_stream.get("variables")
                        if isinstance(stream_variables, Mapping):
                            normalized_stream["variables"] = [
                                {"file": file_name, "model": model_name}
                                for file_name, model_name in stream_variables.items()
                            ]
                        stream = capture(
                            f"cece_data.streams[{index}]",
                            lambda normalized_stream=normalized_stream, index=index: (
                                DataStreamConfig.from_dict(
                                    normalized_stream, f"cece_data.streams[{index}]"
                                )
                            ),
                        )
                        if stream is not None:
                            self._cece_data["streams"].append(stream)
                validate_names = data.get("validate_earthaccess_short_names", False)
                if not isinstance(validate_names, bool):
                    errors.append(
                        "cece_data.validate_earthaccess_short_names must be a boolean"
                    )
                elif validate_names:
                    earthaccess_streams = self._cece_data.get("earthaccess_streams", [])
                    if earthaccess_streams:
                        validate_short_names(earthaccess_streams)

        if "output" in values:
            self._output_config = capture(
                "output", lambda: OutputConfig.from_dict(values["output"])
            )
        if "driver" in values:
            self._driver_config = capture(
                "driver", lambda: DriverConfig.from_dict(values["driver"])
            )
        if "local_time" in values:
            local_time = capture(
                "local_time", lambda: LocalTimeConfig.from_dict(values["local_time"])
            )
            if local_time is not None:
                self._local_time = local_time

        # Parsed last: the field maps cross-reference the species, meteorology,
        # scale-factor, and mask sections, which must be populated first.
        if "nuopc" in values:
            input_keys = (
                set(self._meteorology) | set(self._scale_factors) | set(self._masks)
            )
            fire_schemes = [s for s in self._physics_schemes if s.name == "fire"]
            species_keys = set(self._species)
            for scheme in fire_schemes:
                species_keys.update(scheme.options.get("output_mapping", {}).values())
            nuopc = capture(
                "nuopc",
                lambda: NuopcConfig.from_value(
                    values["nuopc"],
                    species_keys,
                    input_keys,
                    fire_enabled=bool(fire_schemes),
                ),
            )
            if nuopc is not None:
                self._nuopc = nuopc

        validation = self.validate()
        if not validation:
            errors.extend(validation.errors)
        if errors:
            raise ValueError(
                "Invalid configuration:\n"
                + "\n".join(f"  - {error}" for error in errors)
            )

    @property
    def species(self) -> dict[str, list[EmissionLayer]]:
        """dict : Mapping of species names to lists of ``EmissionLayer``."""
        return self._species

    @property
    def physics_schemes(self) -> list[PhysicsSchemeConfig]:
        """list of PhysicsSchemeConfig : Registered physics schemes."""
        return self._physics_schemes

    @property
    def cece_data(self) -> dict[str, Any]:
        """dict : Data stream configuration."""
        return self._cece_data

    @property
    def vertical_config(self) -> VerticalDistributionConfig:
        """VerticalDistributionConfig : Legacy default distribution settings."""
        return self._vertical_config

    @property
    def grid(self) -> dict[str, Any]:
        """dict : Parsed ``driver.grid`` block (lon/lat extents), if present."""
        return self._grid

    @property
    def earthaccess_streams(self) -> list[EarthAccessStreamConfig]:
        """list of EarthAccessStreamConfig : Cloud-streamed NASA Earthdata sources."""
        return self._cece_data.get("earthaccess_streams", [])

    @property
    def vertical_grid(self) -> VerticalGridConfig:
        return self._vertical_grid_config

    @property
    def driver(self) -> DriverConfig | None:
        return self._driver_config

    @property
    def output(self) -> OutputConfig | None:
        return self._output_config

    @property
    def diagnostics(self) -> DiagnosticsConfig | None:
        return self._diagnostics_config

    @property
    def nuopc(self) -> NuopcConfig:
        """NuopcConfig : Fields advertised to a NUOPC host component."""
        return self._nuopc

    @property
    def meteorology(self) -> dict[str, str]:
        return self._meteorology

    @property
    def scale_factors(self) -> dict[str, str]:
        return self._scale_factors

    @property
    def masks(self) -> dict[str, str]:
        return self._masks

    @property
    def met_registry(self) -> dict[str, list[str]]:
        return self._met_registry

    @property
    def temporal_cycles(self) -> dict[str, list[float]]:
        return self._temporal_cycles

    @property
    def temporal_profiles(self) -> dict[str, list[float]]:
        return self._temporal_profiles

    @property
    def local_time(self) -> LocalTimeConfig:
        """LocalTimeConfig : Local-time service settings."""
        return self._local_time


def parse_earthaccess_streams(cece_cfg: dict) -> list[EarthAccessStreamConfig]:
    """Extract ``source: earthaccess`` stream entries from a raw config dict.

    Suitable for use before a full ``CeceConfig`` parse, e.g. to pre-open
    remote datasets while the C++ core is initializing. A stream's
    ``bounding_box`` is auto-derived from ``driver.grid`` extents when the
    stream does not set one explicitly.

    Parameters
    ----------
    cece_cfg : dict
        Top-level CECE configuration dictionary (e.g. from ``yaml.safe_load``).

    Returns
    -------
    list of EarthAccessStreamConfig
        One entry per stream that declares ``source: earthaccess``.
    """
    grid = cece_cfg.get("driver", {}).get("grid", {})
    results: list[EarthAccessStreamConfig] = []
    for stream in cece_cfg.get("cece_data", {}).get("streams", []):
        if stream.get("source") != "earthaccess":
            continue
        bounding_box = stream.get("bounding_box")
        if bounding_box is None:
            bounding_box = _bounding_box_from_grid(grid)
        results.append(
            EarthAccessStreamConfig(
                name=stream.get("name", ""),
                short_name=stream["short_name"],
                temporal_start=stream["temporal_start"],
                temporal_end=stream["temporal_end"],
                variable_map=stream.get("variables", {}),
                bounding_box=bounding_box,
                version=stream.get("version"),
                cloud_hosted=stream.get("cloud_hosted", True),
                daac=stream.get("daac"),
                block_size=stream.get("block_size"),
                cache_type=stream.get("cache_type"),
                use_virtual=stream.get("virtual", False),
            )
        )
    return results
