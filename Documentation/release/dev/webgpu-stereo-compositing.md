# WebGPU stereo image compositing

The WebGPU backend now supports red/blue, anaglyph, interlaced, Dresden,
checkerboard and horizontal split-viewport stereo. Both eyes are rendered and
composed on the GPU without reading the eye images back to the CPU. Anaglyph
color masks and saturation follow the existing stereo compositor. Quad-buffer
stereo (`CrystalEyes`) is not supported.
