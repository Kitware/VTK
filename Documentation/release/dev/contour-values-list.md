## Contour values, labels and bin values as lists

Every filter that keeps a list of contour values now sets and gets the whole
list at once, as `vtkContourFilter` already did: `SetContourValues()` and
`GetContourValues()` (the `contour_values` property in Python) on the
isocontouring and cutting filters (`vtkFlyingEdges3D`, `vtkCutter`,
`vtkMarchingCubes`, `vtkSynchronizedTemplates3D`, `vtkHyperTreeGridContour`,
`vtkBandedPolyDataContourFilter` and 15 more), `SetLabelValues()` and
`GetLabelValues()` (`label_values`) on `vtkSurfaceNets2D`, `vtkSurfaceNets3D`,
`vtkGeneralizedSurfaceNets3D` and `vtkLabeledImagePointSampler`, and
`SetBinValues()` and `GetBinValues()` (`bin_values`) on `vtkBinCellDataFilter`.
They forward to the new `vtkContourValues::SetContourValues()` and
`GetContourValues()`.

```python
contour = vtkFlyingEdges3D(contour_values=[0.25, 0.5, 0.75])
```

Setting the list a filter already has does not modify it, so assigning the
same values again does not make the pipeline re-execute.
