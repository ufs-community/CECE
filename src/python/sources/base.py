"""Provider-neutral access to a caller-supplied labeled dataset."""

from __future__ import annotations

from collections.abc import Hashable, Mapping, Sequence
from datetime import datetime, timedelta
from typing import TYPE_CHECKING

from ..preparation import select_time

if TYPE_CHECKING:
    from typing import Self

    import numpy as np
    import pandas as pd
    import xarray as xr


class DatasetSource:
    """Read selected variables at a bounded time from an xarray dataset.

    A source owns its open dataset until close. Explicit selection is required
    for ensemble dimensions; unresolved dimensions are never averaged.

    Parameters
    ----------
    dataset : xarray.Dataset
        Open dataset whose lifecycle is transferred to this source.
    variables : sequence of str
        Variables to expose on reads.
    tolerance : str, datetime.timedelta or pandas.Timedelta
        Maximum distance for nearest-time selection of timed data.
    """

    def __init__(
        self,
        dataset: xr.Dataset,
        *,
        variables: Sequence[str],
        tolerance: str | timedelta | pd.Timedelta,
    ) -> None:
        self._dataset = dataset
        self.variables = tuple(variables)
        if not self.variables:
            raise ValueError("At least one source variable is required")
        self.tolerance = tolerance
        self._closed = False

    def open(self) -> DatasetSource:
        """Return this source if it has not been closed.

        Returns
        -------
        DatasetSource
            The open source.
        """
        if self._closed:
            raise RuntimeError("Source is closed")
        return self

    def read(
        self,
        time: datetime | np.datetime64 | str,
        selection: Mapping[Hashable, Hashable | Sequence[Hashable] | slice]
        | None = None,
    ) -> xr.Dataset:
        """Select variables and a bounded time from the dataset.

        Parameters
        ----------
        time : datetime-like
            Requested valid time.
        selection : Mapping[Hashable, Hashable | Sequence[Hashable] | slice], optional
            Coordinate labels passed to xarray selection. The ``time`` key is
            rejected (time is selected through ``time`` and the source
            tolerance). When present in the dataset, the ``member``,
            ``ensemble``, ``number``, ``realization``,
            ``forecast_reference_time``, ``cycle``, ``step`` and
            ``lead_time`` dimensions must all be selected explicitly;
            unresolved dimensions are never averaged.

        Returns
        -------
        xarray.Dataset
            Selected fields, retaining their metadata.

        Raises
        ------
        ValueError
            If selection is ambiguous or no time meets the tolerance.
        """
        self.open()
        data = self._dataset[list(self.variables)]
        selection = dict(selection or {})
        if "time" in selection:
            raise ValueError("Select time using the model time and tolerance")
        for dimension in (
            "member",
            "ensemble",
            "number",
            "realization",
            "forecast_reference_time",
            "cycle",
            "step",
            "lead_time",
        ):
            if dimension in data.dims and dimension not in selection:
                raise ValueError(f"Explicit {dimension} selection is required")
        if selection:
            data = data.sel(selection)
        if any(
            name in data.coords for name in ("step", "lead_time", "forecast_period")
        ):
            raise ValueError(
                "Forecast lead coordinates require explicit valid time preparation before source selection"
            )
        if "leadTime" in data.coords and "validDate" not in data.coords:
            raise ValueError(
                "Forecast leadTime requires an explicit valid time coordinate"
            )
        return select_time(data, time, tolerance=self.tolerance)

    def close(self) -> None:
        """Close the owned dataset; repeated calls have no effect."""
        if not self._closed:
            self._dataset.close()
            self._closed = True

    def __enter__(self) -> Self:
        return self.open()

    def __exit__(self, *args: object) -> None:
        self.close()
