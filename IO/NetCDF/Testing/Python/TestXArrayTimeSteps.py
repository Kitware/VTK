"""vtkXArrayCFReader hands vtkNetCDFCFReader one time step at a time.

Selecting the step in xarray keeps xarray's lazy loading: only the step
that is read is loaded. Time index 0, and the first update, when no time
was requested, used to pass every step.
"""
import sys

try:
    import numpy as np
    import xarray as xr
    # It also needs cftime, which xarray doesn't.
    from vtkmodules.util.xarray_support import vtkXArrayCFReader
except ImportError:
    print("This test requires numpy, xarray and cftime!")
    from vtkmodules.test import Testing
    Testing.skip()

from vtkmodules.vtkCommonDataModel import vtkDataObject
from vtkmodules.vtkCommonExecutionModel import vtkStreamingDemandDrivenPipeline

NT, NLAT, NLON = 6, 4, 5


def make_dataset():
    air = np.arange(NT * NLAT * NLON, dtype=np.float32).reshape(NT, NLAT, NLON)
    return xr.Dataset(
        {"air": (("time", "lat", "lon"), air, {"units": "K"})},
        coords={
            "time": np.datetime64("2020-01-01", "ns")
            + np.arange(NT) * np.timedelta64(6, "h"),
            "lat": ("lat", np.linspace(-30, 30, NLAT), {"units": "degrees_north"}),
            "lon": ("lon", np.linspace(0, 90, NLON), {"units": "degrees_east"}),
        },
    )


def air_values(reader):
    output = reader.GetOutputDataObject(0)
    array = output.GetPointData().GetArray("air") or output.GetCellData().GetArray("air")
    return np.array([array.GetValue(i) for i in range(array.GetNumberOfValues())])


failures = []


def check(label, condition):
    if not condition:
        failures.append(label)
        print("FAILED:", label)


ds = make_dataset()
reader = vtkXArrayCFReader()
reader.SetXArray(ds)

# No time requested: the first step.
reader.Update()
check("first update reads step 0", np.array_equal(np.sort(air_values(reader)),
                                                 np.sort(ds.air[0].values.ravel())))
# The reader keeps the arrays it hands to vtkNetCDFCFReader in _arrays.
check("first update holds one step", reader._arrays["air"].shape == (NLAT, NLON))

steps = reader.GetOutputInformation(0).Get(vtkStreamingDemandDrivenPipeline.TIME_STEPS())
check("time steps", len(steps) == NT)
for i in (3, 0, 5, 0):
    reader.UpdateTimeStep(steps[i])
    check(f"step {i} values", np.array_equal(np.sort(air_values(reader)),
                                             np.sort(ds.air[i].values.ravel())))
    check(f"step {i} holds one step", reader._arrays["air"].shape == (NLAT, NLON))

# A dataset without a time dimension, even if a time is requested.
reader = vtkXArrayCFReader()
reader.SetXArray(ds.isel(time=2, drop=True))
reader.Update()
check("no time dimension", np.array_equal(np.sort(air_values(reader)),
                                          np.sort(ds.air[2].values.ravel())))
reader.UpdateTimeStep(10.0)
check("no time dimension, time requested",
      np.array_equal(np.sort(air_values(reader)), np.sort(ds.air[2].values.ravel())))

# A time axis that starts before 1970, where times are negative, on a
# reversed view of a larger array: every step must come from the view.
backing = np.stack([np.full((NLAT, NLON), v, dtype=np.float32) for v in (10, 20, 30, 40)])
epoch = xr.Dataset(
    {"air": (("time", "lat", "lon"), backing[2::-1])},
    coords={
        "time": np.array(["1969-12-31", "1970-01-01", "1970-01-02"], dtype="datetime64[ns]"),
        "lat": ("lat", np.linspace(-30, 30, NLAT), {"units": "degrees_north"}),
        "lon": ("lon", np.linspace(0, 90, NLON), {"units": "degrees_east"}),
    },
)
reader = vtkXArrayCFReader()
reader.SetXArray(epoch)
reader.Update()
check("before 1970, first update", set(air_values(reader)) == {30.0})
steps = reader.GetOutputInformation(0).Get(vtkStreamingDemandDrivenPipeline.TIME_STEPS())
for i, expected in ((1, 20.0), (2, 10.0), (0, 30.0)):
    reader.UpdateTimeStep(steps[i])
    check(f"before 1970, step {i}", set(air_values(reader)) == {expected})
    info = reader.GetOutputDataObject(0).GetInformation()
    check(f"before 1970, step {i} time",
          info.Get(vtkDataObject.DATA_TIME_STEP()) == steps[i])

# A reader reused for a dataset without time advertises no times.
reader.SetXArray(epoch.isel(time=0, drop=True))
reader.Update()
info = reader.GetOutputInformation(0)
check("reused without time, no time steps",
      not info.Has(vtkStreamingDemandDrivenPipeline.TIME_STEPS()))
check("reused without time, no time range",
      not info.Has(vtkStreamingDemandDrivenPipeline.TIME_RANGE()))
check("reused without time, values", set(air_values(reader)) == {30.0})

if failures:
    sys.exit(1)
print("all checks passed")
