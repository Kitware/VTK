## vtkCellQuality handles input without cells

`vtkCellQuality` gives an empty `CellQuality` array for a `vtkPolyData` or
`vtkUnstructuredGrid` without cells, instead of crashing. This also fixes
`vtkmodules.util.functions.area()` and the other cell quality functions on
empty datasets.
