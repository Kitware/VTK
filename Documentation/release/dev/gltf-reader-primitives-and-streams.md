# vtkGLTFReader fixes for multiple primitives and streams

`vtkGLTFReader` now handles meshes with several primitives correctly. Every primitive
gets field data such as `globalTransform`, and each one is updated in its own block when
the time step changes. Previously, only the first primitive received this field data, and
the other primitives were not animated.

When reading from a `Stream`, `vtkGLTFReader` now keeps the enabled animations, the current
scene, and the loaded model between updates. Previously, animations did not work with streams.
