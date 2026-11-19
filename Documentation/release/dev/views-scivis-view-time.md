## ViewsScivis: view time

`vtkScivisView` now has a time, as views do in ParaView. When the view updates,
it hands its time to each data representation, which asks its input for that
time step, so every pipeline in a view is shown at the same time. Static data
is not re-executed when the time changes.

```python
view.SetViewTime(0.5)        # or view.view_time = 0.5
view.Render()
view.GetTimeSteps()          # union of the time steps of the data shown
view.ResetViewTime()         # stop asking for a time
```

- `vtkScivisView::SetViewTime()`, `GetViewTime()`, `GetViewTimeValid()`,
  `ResetViewTime()`; `GetTimeSteps()` and `GetTimeRange()` report what the
  data in the view offers, without executing any pipeline.
- `vtkScivisDataRepresentation::SetUpdateTime()` / `ResetUpdateTime()` request
  `UPDATE_TIME_STEP` from the input; a representation used on its own can be
  given a time directly. `HasTemporalInput()` tells whether the input reports
  `TIME_STEPS` or `TIME_RANGE`.

## ViewsScivis: direct window renders are prepared

Rendering a `vtkScivisView`'s window directly (an interactor, or an
application streaming frames from the window) now brings the view up to date
first, as `vtkScivisView::Render()` does: pipelines execute and the scalar
bars follow what is colored. The view observes its window's `StartEvent`.

## ViewsScivis: annotation layer

`vtkScivisView::GetAnnotationRenderer()` is a renderer in a layer above the
scene, covering the same viewport and sharing its camera, that draws 2D
annotations: text overlays and scalar bars. It is not interactive, so picking
and selection reach the scene underneath. A window given with
`SetRenderWindow()` now also gets the annotation layer and prepares the view on
direct renders.
