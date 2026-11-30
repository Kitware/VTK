# Horned-lizard Gaussian splatting GLB

`hornedlizard_small_d3.glb` contains 13,296 Gaussians with spherical harmonic
degrees zero through three, using the uncompressed `KHR_gaussian_splatting`
extension. It was converted with splat-transform v3.12.0 (commit `5d5be2b`):

```sh
splat-transform hornedlizard_small_d3.spz hornedlizard_small_d3.glb
```

The source is F3D's `hornedlizard_small_d3.spz` at commit
`544ff82d7edf260e25a4ab793a3e2b3a77529a78`:
https://github.com/f3d-app/f3d/tree/544ff82d7edf260e25a4ab793a3e2b3a77529a78/testing/data

F3D identifies this as a modified Niantic SPZ sample under MIT. The converted
GLB retains that license:

```text
MIT License

Copyright (c) 2024 Niantic Labs

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
