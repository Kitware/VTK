## vtkGeometryFilterDispatcher: implicit original ids for polydata passed through

A polydata passed through `vtkGeometryFilterDispatcher` without triangulation gets its
original point and cell ids as implicit (affine) arrays rather than new arrays of 0, 1,
2, ...: for a 44 million point cloud, 60 ms and about 1 GB less on every update.

This changes the type of the `vtkOriginalPointIds` and `vtkOriginalCellIds` arrays. They
are implicit arrays for a polydata passed through, and filters that copy them, such as
the feature edges or normals the dispatcher can add, make a
`vtkAOSDataArrayTemplate<vtkIdType>`. Neither is a `vtkIdTypeArray`, so code that
downcasts them to `vtkIdTypeArray` gets null: read them as a `vtkDataArray` or with
`vtkArrayDispatch`. The OpenGL and ANARI polydata mappers' selection code and
`vtkSurfaceRepresentation` now read them this way.
