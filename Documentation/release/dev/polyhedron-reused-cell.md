## vtkPolyhedron finds the distance to a point in a reused cell

`vtkPolyhedron::EvaluatePosition()` returns the right distance to a point outside the cell
when the polyhedron was loaded into a `vtkGenericCell` that held another polyhedron before,
as filters that find cells do. It returned a squared distance of -1, so
`vtkJumpAndWalkCellLocator`, which accepts a point outside a cell within a tolerance, kept a
streamline of `vtkStreamTracer` in a polyhedron it had left: the velocity was extrapolated from
that cell and the streamline left the flow. The locator `vtkStreamTracer` uses by default in
ParaView is `vtkJumpAndWalkCellLocator`, so streamlines in meshes with polyhedral cells, such as
OpenFOAM meshes, were wrong.
