# vtkStaticCleanPolyData no longer leaks its merging array name

`vtkStaticCleanPolyData` now frees the `MergingArray` string in its
destructor. Previously every instance leaked it.
