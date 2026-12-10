## vtkmDataArray supports concurrent first access

Reading or writing a `vtkmDataArray` from several threads at once, such as in a
`vtkSMPTools::For` loop, could crash with `pure virtual method called` or a
segmentation fault when it was the first access to the array. This happened, for
example, in `vtkPolyData::BuildCells` on the output of `vtkmContour`. The array
now keeps the helper it replaces on first access alive until it is safe to free,
so concurrent accesses no longer crash.
