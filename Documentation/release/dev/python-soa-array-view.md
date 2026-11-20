## Single-component SOA arrays convert to numpy without a copy

`numpy.asarray()` on a single-component `VTKSOAArray` (a
`vtkSOADataArrayTemplate` in Python) used to copy the values. It now returns
a view of the array's buffer, as it already did for AOS arrays, so writing to
the result changes the VTK array. `numpy.array()` and `.copy()` still copy.
This also removes a copy from every numpy function without an SOA-specific
implementation, and from indexing with a single-component SOA array.

A multi-component SOA array still needs a copy, since numpy expects the
components interleaved. The warning that numpy functions without an
SOA-specific implementation give about this copy now appears only for
multi-component arrays.

Since these are views of VTK's memory, SOA arrays now warn when they
reallocate while such views are still in use, as AOS arrays do. An empty
multi-component SOA array converts to shape `(0, n)` with the array's dtype,
not `(0,)` float64.
