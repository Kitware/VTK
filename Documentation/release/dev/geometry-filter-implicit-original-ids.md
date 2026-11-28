## vtkGeometryFilterDispatcher: implicit original ids for polydata passed through

A polydata passed through `vtkGeometryFilterDispatcher` gets its original point
and cell ids as implicit (affine) arrays rather than new arrays of 0, 1, 2, ...:
for a 44 million point cloud, 60 ms and about 1 GB less on every update.
