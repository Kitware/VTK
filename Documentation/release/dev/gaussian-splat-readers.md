# SPZ and SPLAT Gaussian splatting readers

The new `VTK::IOGaussianSplatting` module in `IO/GaussianSplatting` provides
`vtkSPZReader` and `vtkSplatReader`, adapted from F3D's readers.

`vtkSplatReader` reads binary, little-endian 32-byte SPLAT records.
`vtkSPZReader` reads gzip-compressed SPZ versions 2 and 3, including spherical
harmonic degrees zero through three. Both accept a filename or a seekable
`vtkResourceStream`; the stream takes precedence. `CanReadFile()` also accepts
either one. It is a non-destructive probe, not a complete format validation.

Both readers produce `vtkPolyData` with points and decoded point arrays:

- `scale`: three floating-point Gaussian axis scales.
- `rotation`: four floating-point quaternion components in WXYZ order.
- Active `color` scalars: unsigned-char RGBA, including decoded opacity.
- For SPZ, unsigned-char spherical harmonic arrays `sh_degree_1`, `sh_degree_2`,
  and `sh_degree_3`, with 9, 15, and 21 components. Each tuple contains RGB
  coefficients ordered by increasing spherical harmonic order `m`. For degree
  `l`, `m` ranges from `-l` to `+l`, identifying the `2l + 1` directional basis
  functions within that degree. Each basis function has consecutive red, green,
  and blue coefficients; for degree 1, the tuple stores RGB for `m = -1`, then
  RGB for `m = 0`, then RGB for `m = +1`. Each byte `b` encodes the coefficient
  `(b - 128) / 128`, so 128 is zero and the range is `[-1, 127/128]`.

The reader tests cover file and stream inputs, decoded arrays, malformed data,
SPZ versions and SH degrees.
