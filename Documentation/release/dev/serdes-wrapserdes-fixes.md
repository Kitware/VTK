# Fix vtkWrapSerDes for more kinds of properties and methods

`vtkWrapSerDes` now skips two kinds of property, with a reason in the generated
code, instead of generating code that does not compile or stopping with an
error:

- A collection-like property, one with `AddX()`, `RemoveX()` and
  `RemoveAllXs()`, on a class that is not a `vtkCollection` and has no `GetX(i)`
  to read the items back. The generator used to emit calls to
  `GetNumberOfXs()` and `GetX(i)`, which do not exist on such classes.
- An object that has a setter, but whose only getter fills an out-parameter. An
  example is `vtkBoxWidget`, which has `SetTransform(vtkTransform*)` and
  `GetTransform(vtkTransform*)`. There is no instance to serialize.

The generated invokers also compile in two more cases:

- Operators, such as `vtkEvent::operator==`, are no longer exposed as methods.
- A size hint that is an expression, such as
  `VTK_SIZEHINT(3 * GetNumberOfPoints())`, is now written correctly.

Due to this, VTK now serializes `vtkBoundedPlanePointPlacer`,
`vtkClosedSurfacePointPlacer` and `vtkEvent`. The bounding planes of the point
placers are serialized through `GetBoundingPlanes()`.
