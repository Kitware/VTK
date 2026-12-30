## WebGPU: block colors on points, and shaded edge tubes

With the WebGPU backend, `vtkCompositePolyDataMapper` now draws the points of a points
representation, and vertex cells, in their block colors; it drew them in the actor's color. Points
that vertex visibility draws over a surface keep the vertex color.

Edges drawn as tubes over a surface (`EdgeVisibility` with `RenderLinesAsTubes`) are now shaded
like the OpenGL backend's: the normal turns around the tube, instead of darkening the sides of the
edge. Edges with a width or an opacity of 0 leave the shading of the surface alone.
