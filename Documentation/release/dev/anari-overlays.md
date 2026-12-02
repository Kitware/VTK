# 2D actors in the pure-ANARI render window

`vtkAnariRenderWindow` now draws 2D actors on top of the frame the ANARI
device renders, without needing OpenGL. This lets you show scalar bars, text
and annotations on machines without a graphics stack, such as HPC nodes with
general-purpose GPUs.

Your scene setup doesn't change:

* 2D actors in any renderer draw themselves with their own layout code, as
  under OpenGL: `vtkScalarBarActor`, `vtkTextActor`, `vtkCornerAnnotation`,
  `vtkLegendBoxActor` and any `vtkActor2D` drawn with a `vtkPolyDataMapper2D`
  or `vtkTextMapper`. The new `vtkAnariPolyDataMapper2D` and `vtkAnariTexture`
  overrides rasterize them on the CPU, matching OpenGL rendering without
  multisampling. The object factory selects them whenever it selects
  `vtkAnariRenderWindow`.
* Overlays are on by default. When frames are composited across processes,
  call `vtkAnariRenderWindow::DrawOverlaysOff()`; otherwise each process's
  overlays are blended into the composited image.

The overlays are drawn into the frame the window already copies back to host
memory, so they add no GPU transfer.

3D props in renderers other than the first are not drawn yet; each class
is reported once in a trace-level log message. 2D actors placed in the
background (`vtkProperty2D::SetDisplayLocationToBackground`) are not drawn.
The hybrid OpenGL ANARI pass is unchanged.
