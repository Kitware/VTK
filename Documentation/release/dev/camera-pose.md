## Set camera position, focal point and view-up together

In C++, `camera->SetPose(position, focalPoint, viewUp)` takes three vectors in
world coordinates. A changed pose emits a single `ModifiedEvent` after the
camera has updated its transforms. An observer, including a second renderer
sharing the camera, sees the complete pose.

Python exposes the same operation through a `pose` property. Read it to save
a view and assign it to restore one. A mapping names the three vectors in any
order. The getter returns the same three-vector tuple as before.

```python
camera = vtkCamera()
camera.pose = dict(position=(16, 9, 14), focal_point=(0, 0, 0), view_up=(0, 0, 1))
saved = camera.pose
camera.pose = ((0, 0, 12), (0, 0, 0), (0, 1, 0))
camera.pose = saved
```

Projection mode, view angle, parallel scale and clipping range are separate
camera properties. Call the renderer’s or view’s `ResetCamera()` to fit the
scene when desired.
