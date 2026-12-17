## WebGPU: points far from the origin keep their precision

The WebGPU backend converts point coordinates to single precision for the GPU, so points that are
close together far from the origin collapsed onto each other. Like the OpenGL backend, it now
subtracts a shift from the points in double precision before the conversion and adds it back to
the actor's model to world matrix. `vtkPolyDataMapper::SetVBOShiftScaleMethod()` chooses the
shift: by default the center of the points, when they are far from the origin relative to their
size, or the camera's focal point or near plane with `FOCAL_POINT_SHIFT_SCALE` and
`NEAR_PLANE_SHIFT_SCALE`. The WebGPU backend shifts the points but does not scale them. Unlike
the OpenGL backend, it does not shift points near the origin for spanning a very large or small size.
