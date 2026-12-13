# FXAA antialiasing for WebGPU

The WebGPU renderer now supports the existing `vtkRenderer::UseFXAA` and
`vtkFXAAOptions` API. Enable it with `UseFXAAOn()`:

```cpp
vtkNew<vtkWebGPURenderer> renderer;
renderer->UseFXAAOn();
```

The implementation ports VTK's OpenGL FXAA shader, including its contrast
thresholds, subpixel blending controls, both endpoint-search algorithms, and
debug modes. The default high-quality endpoint search handles single-pixel
lines, and `SetFXAAOptions()` supplies the same settings on either backend.

FXAA runs after opaque and translucent geometry, before volumes and 2D
overlays. Each enabled renderer filters its current viewport before later
renderers draw. As with OpenGL, color already present from earlier renderers
is part of the filter's input. Custom render passes control their own rendering
and bypass this automatic FXAA step.

When FXAA applies, the renderer dispatches its post-render compute pipelines
before its post-rasterization actors and FXAA. Compute-written color is filtered
before volumes, overlays, and later renderers draw. In stereo, these pipelines
run once per eye.

In normal rendering, the filter changes RGB while retaining each original
pixel's alpha, matching OpenGL. It preserves depth and selection attachments
and is bypassed during hardware selection. Offscreen rendering and screenshots
use the same filtered color as onscreen presentation. FXAA remains off by default.
