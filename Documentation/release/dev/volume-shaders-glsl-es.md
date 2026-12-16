## Volume rendering shaders compile with GLSL ES

`vtkOpenGLGPUVolumeRayCastMapper` failed to compile its shader on WebGL 2 and OpenGL ES
when a volume used a label map mask, the isosurface blend mode, or a 2D transfer function
with a single scalar component, so the volume was not drawn. The shader mixed integers
and floats in comparisons, arithmetic and function arguments. Desktop GLSL converts the
integers implicitly; GLSL ES does not. Those volumes now render on WebGL 2 and OpenGL ES
as well.
