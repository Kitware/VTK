# vtkImplicitPolyDataDistance no longer reads uninitialized values

`vtkImplicitPolyDataDistance` now returns `NoValue` when no closest cell is
found, as for a surface that holds only degenerate triangles. Previously it
used an unset closest point and returned NaN.
