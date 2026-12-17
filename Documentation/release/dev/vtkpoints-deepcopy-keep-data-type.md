## vtkPoints can deep copy without converting the data type

`vtkPoints::DeepCopy()` converts the values to the data type of the destination, so copying double
points into default (float) points loses precision. This is unchanged, since filters rely on it, and
now documented. The new `vtkPoints::DeepCopyWithoutTypeConversion()` first takes the data type of
the source, so the values are copied as they are.
