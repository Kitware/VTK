# bonsai_small.ply

This Gaussian splatting point cloud contains 2,655 Gaussians. It was copied
unchanged from F3D's `testing/data/bonsai_small.ply` at commit
`544ff82d7edf260e25a4ab793a3e2b3a77529a78`:

https://github.com/f3d-app/f3d/blob/544ff82d7edf260e25a4ab793a3e2b3a77529a78/testing/data/bonsai_small.ply

The file stores positions, degree-zero through degree-three spherical harmonic
coefficients, opacity logits, logarithmic scales, and quaternion rotations.
`TestPointGaussianMapperPLY` renders the degree-zero colors with the decoded
scales and opacities using `vtkPointGaussianMapper`.

F3D's `testing/data/DATA_LICENSES.md` identifies this dataset as covered by
F3D's BSD 3-Clause license.

## License

```text
SPDX-License-Identifier: BSD-3-Clause
SPDX-FileCopyrightText: 2019-2021 Kitware SAS
SPDX-FileCopyrightText: 2021-2025 Michael Migliore, Mathieu Westphal
SPDX-FileCopyrightText: 2025 F3D-APP Foundation
```

The full copyright notice, license conditions, and disclaimer are retained in
[F3D_LICENSE.txt](../../../Rendering/OpenGL2/F3D_LICENSE.txt).
