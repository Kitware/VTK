## Plane cutters orient their output along the plane normal

`vtk3DLinearGridPlaneCutter`, `vtkStructuredDataPlaneCutter` and `vtkPlaneCutter`
wound the polygons and triangles they generate against the plane normal, while
the normals they generate are the plane normal. Their output now faces the
plane normal, so renderers that use the winding, such as with back-face culling
or one-sided lighting, shade it correctly.

`vtkFlyingEdgesPlaneCutter` generated the opposite of the plane normal, contrary
to its documentation. It now generates the plane normal, and orients its
triangles along it like the other plane cutters. `vtkPlaneCutter` therefore
generates the same normals for every type of input.

`vtkPolyDataPlaneCutter` oriented its lines depending on the first point of
each polygon. They now consistently have the side the plane normal points to on
their left, when looking down the normal of the cut polygon.

`vtkContour3DLinearGrid` has a new `FlipNormals` option, which reverses the
order of the points of each output cell, and so the direction of the normals it
computes. `vtk3DLinearGridPlaneCutter` uses it to orient its output at no
extra cost.
