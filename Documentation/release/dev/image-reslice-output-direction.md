## vtkImageReslice: GetOutputDirection() returns the whole direction

`vtkImageReslice::GetOutputDirection()` returned 3 of the direction's 9
values to wrapped languages; it now returns all 9. The C++
`GetOutputDirection(double&, double&, double&)` and
`GetOutputDirection(double[3])` overloads, which also gave only the first
row, are replaced by `GetOutputDirection(double[9])`: callers that pass a
3-element array must pass a 9-element one.
