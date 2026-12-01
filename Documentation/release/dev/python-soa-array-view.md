## Single-component SOA arrays convert to numpy without a copy

`numpy.asarray()` on a single-component `VTKSOAArray` now returns a view of
the array's memory, as for AOS arrays, so writing to it changes the VTK array.
SOA arrays warn when they reallocate while such views are in use, unless the
memory belongs to a numpy array given to VTK, which VTK doesn't free; AOS
arrays no longer warn for such memory either. An empty
multi-component SOA array converts to shape `(0, n)` with the array's dtype.
