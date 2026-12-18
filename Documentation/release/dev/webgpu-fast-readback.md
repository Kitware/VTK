## Faster pixel readback from WebGPU render windows

Reading the colors or the selection ids of a WebGPU render window
(`GetPixelData`, `GetRGBACharPixelData`, `vtkWindowToImageFilter`, hardware
selection) copies whole rows instead of converting each component through a
function call: rendering and reading back a 1920 x 1080 offscreen frame takes
about 4 ms instead of 25 ms on an Apple M1 Max.
