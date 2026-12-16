## Volume rendering shaders compile with GLSL ES

`vtkOpenGLGPUVolumeRayCastMapper` failed to compile its shader on WebGL 2 and OpenGL ES 3
in several configurations, so the volume was not drawn:

- a label map mask,
- the isosurface and average intensity blend modes,
- a 2D transfer function with a single scalar component,
- shading with clipping planes and `UseClippedVoxelIntensity`,
- normals computed from opacity together with a gradient opacity function.

The shader mixed integer and floating-point values in comparisons, arithmetic and function
arguments. Desktop GLSL converts the integers implicitly; GLSL ES does not. These configurations now
render on WebGL 2 and OpenGL ES 3 as well.
