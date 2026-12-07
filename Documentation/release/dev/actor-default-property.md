## vtkActor always has a property

`vtkActor` now creates its `vtkProperty` in the constructor instead of on the first
`GetProperty()` call. As a result, `GetProperty()` no longer modifies the actor and never
returns `nullptr`. If you pass `nullptr` to `SetProperty()`, it calls `MakeProperty()` and
uses the returned object.

The default property is now always a plain `vtkProperty`. Previously the first
`GetProperty()` call created it through `MakeProperty()`, so a subclass override of
`MakeProperty()` supplied the default. Now `MakeProperty()` is only called when
`SetProperty(nullptr)` is used. Subclasses that override it to supply a custom property type
should also call `SetProperty()` in their own constructor.
