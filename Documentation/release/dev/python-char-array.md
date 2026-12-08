## `vtkCharArray` behaves like the other VTK arrays in Python

`vtkCharArray`, and the AOS and SOA array templates for C `char`, now have
the numpy-like Python interface of the other VTK arrays, with int8 values.
`numpy.asarray()` of a `vtkCharArray` still gives bytes (`S1`).
