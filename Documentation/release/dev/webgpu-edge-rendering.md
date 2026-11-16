# WebGPU edge rendering

The WebGPU backend now honors `vtkProperty::EdgeOpacity` and point edge flags
for polygon wireframes and visible surface edges. Changes to edge flags also
refresh composite meshes without requiring changes to their connectivity.

Ordinary surface edges use the requested edge color without surface lighting,
and their width follows the same pixel coverage calculation as OpenGL. Edges
rendered as tubes continue to receive lighting.
