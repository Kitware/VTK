# Gaussian splatting test data

The following files were copied without content changes from F3D's `testing/data` at commit
`544ff82d7edf260e25a4ab793a3e2b3a77529a78`:

https://github.com/f3d-app/f3d/tree/544ff82d7edf260e25a4ab793a3e2b3a77529a78/testing/data

- `bicycle_small.splat`: 52,293 Gaussians depicting a bicycle beside a bench,
  binary SPLAT records. Copied from F3D's `small.splat`.
- `hornedlizard_small_d0.spz` through `hornedlizard_small_d3.spz`: 13,296
  Gaussians each, SPZ version 2, with SH degrees zero through three.
- `bonsai.spz`: 2,655 Gaussians, SPZ version 3, with degree-three SH.
- `bonsai_small.ply`: 2,655 Gaussians, with degree-three SH. See
  [bonsai_small.README.md](bonsai_small.README.md) for details and licensing.
- `empty.splat`, `invalid.splat`, and `invalid_spz_*.spz`: malformed inputs
  from F3D's reader and application tests.

The SPZ degree tests check the original Niantic sample data after F3D's
conversion to the indicated SH degree. The version-three test checks the
four-byte rotation layout and the following SH block.

Rendering tests cover the bonsai PLY, bicycle SPLAT, and degree-three SPZ
samples using the Gaussian mapper. CPU-sorted instancing and GPU sorting
share baselines where applicable.

## Licenses

F3D's `DATA_LICENSES.md` applies its BSD 3-Clause notice to the files other
than the horned-lizard samples:

```text
SPDX-License-Identifier: BSD-3-Clause
SPDX-FileCopyrightText: 2019-2021 Kitware SAS
SPDX-FileCopyrightText: 2021-2025 Michael Migliore, Mathieu Westphal
SPDX-FileCopyrightText: 2025 F3D-APP Foundation
```

These are the same BSD 3-Clause terms as VTK's; see
[Copyright.txt](../../../Copyright.txt).

The `hornedlizard_small_d*.spz` files are identified by F3D as modified
Niantic SPZ samples under MIT:

```text
SPDX-License-Identifier: MIT
SPDX-FileCopyrightText: 2024 Niantic Labs
```

The full notice is in [LICENSE.spz](LICENSE.spz). Upstream license:
https://github.com/nianticlabs/spz/blob/main/LICENSE
