# Gaussian splatting reader and mapper integration tests

Dataset rendering tests combine vtkPLYReader, vtkSPZReader, and vtkSplatReader
with vtkPointGaussianMapper. The bonsai PLY cases cover the default path and
spherical harmonic colors with sorted geometry-shader and instanced rendering.
SPLAT and SPZ cases cover CPU-sorted instancing and GPU sorting where supported.
The CPU and GPU paths reuse image baselines.
