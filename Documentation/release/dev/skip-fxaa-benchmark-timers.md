# Skip unused FXAA benchmark timer queries by default

`vtkOpenGLFXAAFilter` now allocates and executes its internal OpenGL
benchmark timer queries only when `FXAA_BENCHMARK` is defined. Previously,
every FXAA render frame allocated and polled timestamp queries whose results
were discarded in normal builds, which could trigger NVIDIA OpenGL driver
heap corruption in multi-window threaded Qt Quick applications.
