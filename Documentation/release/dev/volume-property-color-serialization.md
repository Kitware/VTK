## Saving a volume property keeps its color transfer functions

Serializing a `vtkVolumeProperty` called `GetGrayTransferFunction()` and
`GetRGBTransferFunction()`, which create a missing function and switch the
component to it, so an RGB-colored property turned gray and a gray one came
back with a default RGB ramp. `vtkVolumeProperty` is now serialized by hand:
the state keeps the functions each component stores and marks the one that
colors it. The new `GetStoredGrayTransferFunction()` and
`GetStoredRGBTransferFunction()` return a stored function without creating one.

Applying a state never removes a stored function, since a partial update is
merged into a saved state that can predate a function created by a method call.
States from earlier versions load as before, with the RGB function winning.
