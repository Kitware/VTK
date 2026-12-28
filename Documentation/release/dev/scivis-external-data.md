## ViewsScivis: external data in representations

`vtkVolumeRepresentation`'s mapper delegate may draw a `vtkExternalDataObject`
(a Python data object, say): the representation takes its arrays and bounds from
`Describe()` and its ranges and default transfer functions from `ComputeRange()`.
`vtkSurfaceRepresentation` draws an external data object as what it converts to,
unless a geometry delegate takes it as it is. Without a delegate, a view on a
backend other than OpenGL refuses a volume representation with an error rather
than making OpenGL calls; `vtkWebGPURenderWindow::GetRenderingBackend()` now
returns `"WebGPU"`. `vtkWebGPUExternalVolumeMapper` takes its bounds from an
external input's `Describe()` when none were set.
