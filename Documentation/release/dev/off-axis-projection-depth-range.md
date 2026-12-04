# Off-axis projection respects the requested depth range

`vtkCamera` off-axis projection (`UseOffAxisProjection`) now respects the depth
range passed to `GetProjectionTransformMatrix()` and applies the camera's
`UserTransform`, as the normal perspective and parallel projections already did.
Due to a bug, it previously always produced OpenGL's [-1, 1] depth range.

After this fix, the WebGPU backend no longer clips geometry close to the near
plane, and world/display conversions with an off-axis camera now return correct
depths.
