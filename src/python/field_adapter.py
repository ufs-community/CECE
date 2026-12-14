"""Convert named scientific fields into the existing CECE column/axis storage."""

from __future__ import annotations

import numpy as np

_ALIASES = {
    "dimensionless": "1",
    "none": "1",
    "m/s": "m s-1",
    "W/m2": "W m-2",
    "kg/m2/s": "kg m-2 s-1",
}


def _labeled_array(value, spec, grid):
    units = value.attrs.get("units")
    if units is None:
        expectation = (
            f" (expected {spec.units})"
            if spec.units not in ("caller", "source_contract")
            else ""
        )
        raise ValueError(
            f"{spec.name}: units are required for labeled inputs{expectation}"
        )
    if (
        spec.units not in ("caller", "source_contract")
        and _ALIASES.get(units, units) != spec.units
    ):
        raise ValueError(
            f"{spec.name}: incompatible units {units!r}; expected {spec.units!r}"
        )
    extra = () if spec.axis == "surface" else (spec.axis,)
    expected = grid.dims + extra
    # A singleton surface/vertical axis may be implicit, but never invent
    # vegetation/biome layers or reinterpret them as atmospheric levels.
    if spec.extent == 1 and spec.axis != "biome" and set(value.dims) == set(grid.dims):
        expected = grid.dims
    if set(value.dims) != set(expected) or len(value.dims) != len(expected):
        raise ValueError(
            f"{spec.name}: dimensions {value.dims} must identify {expected}"
        )
    for axis, coords in grid.coordinates().items():
        if axis not in value.coords:
            raise ValueError(
                f"{spec.name}: {axis} coordinates are required for labeled inputs"
            )
        target = np.asarray(coords[1] if isinstance(coords, tuple) else coords)
        actual = np.asarray(value.coords[axis].values)
        if actual.shape != target.shape or not np.allclose(
            actual, target, rtol=0, atol=1e-10
        ):
            raise ValueError(
                f"{spec.name}: {axis} coordinates differ; explicitly prepare/regrid inputs first"
            )
    if spec.axis == "level" and spec.extent > 1 and "level" not in value.coords:
        raise ValueError(
            f"{spec.name}: level coordinates are required for labeled inputs"
        )
    if (
        spec.axis == "level"
        and "level" in value.coords
        and not np.array_equal(value.level.values, grid.levels)
    ):
        raise ValueError(
            f"{spec.name}: vertical coordinates differ; explicit interpolation is required"
        )
    return value.transpose(*expected).values


def canonical_field(value, spec, grid):
    """Validate and return an owned float64 (column, axis) Fortran array.

    NumPy inputs use canonical units. Labeled inputs must declare units and
    match coordinates; this function never silently regrids or interpolates.

    Parameters
    ----------
    value : array-like or xarray.DataArray
        Field values in canonical units, or a labeled field with units.
    spec : SchemeFieldSpec
        Field contract (name, units, axis, extent).
    grid : Grid
        Model grid the field must match.

    Returns
    -------
    numpy.ndarray
        Owned float64 Fortran-ordered array with shape (column, axis).
    """
    if hasattr(value, "dims") and hasattr(value, "attrs"):
        value = _labeled_array(value, spec, grid)
    array = np.asarray(value, dtype=np.float64)
    shape = grid.shape if spec.axis == "surface" else grid.shape + (spec.extent,)
    if array.ndim == 0:
        if spec.axis == "biome":
            raise ValueError(f"{spec.name}: explicit biome fractions are required")
        array = np.full(shape, array.item())
    allowed = {shape, (grid.ncol, spec.extent)}
    if spec.extent == 1:
        allowed |= {grid.shape, (grid.ncol,)}
    if array.shape not in allowed:
        raise ValueError(f"{spec.name}: dimensions {array.shape} do not match {shape}")
    if not np.all(np.isfinite(array)):
        raise ValueError(f"{spec.name}: non-finite values are not allowed")
    if spec.name in ("solar_cosine", "solar_zenith_cosine") and np.any(
        (array < -1) | (array > 1)
    ):
        raise ValueError(f"{spec.name}: solar cosine must be in [-1, 1]")
    # Physical domains mirroring SchemeRuntime::set_field. Caller-unit and
    # other unpinned fields (base_anthropogenic_nox, multiplier_input) are
    # intentionally unchecked.
    if spec.name in (
        "temperature",
        "soil_temperature",
        "surface_temperature",
    ) and np.any(array <= 0):
        raise ValueError(f"{spec.name}: must be positive (Kelvin)")
    if (
        spec.name
        in (
            "leaf_area_index",
            "leaf_area_index_prev",
            "par_direct",
            "par_diffuse",
            "wind_speed",
            "wind_speed_squared",
            "soilnox_canopy_nox",
            "soil_fertilizer",
            "deposited_nitrogen",
            "soilnox_pulse_factor",
            "soil_nox_emissions",
        )
        or spec.name.startswith("AEF_")
    ) and np.any(array < 0):
        raise ValueError(f"{spec.name}: must be nonnegative")
    if spec.name in (
        "soil_moisture",
        "soil_moisture_root",
        "soilnox_land_fractions",
        "soilnox_arid_fraction",
        "soilnox_nonarid_fraction",
    ) and np.any((array < 0) | (array > 1)):
        raise ValueError(f"{spec.name}: must be in [0, 1]")
    return np.array(
        array.reshape(grid.ncol, spec.extent), dtype=np.float64, order="F", copy=True
    )
