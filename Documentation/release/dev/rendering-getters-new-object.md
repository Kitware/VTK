## Rendering: getters that crashed on a new object

- `vtkLightActor::GetConeProperty()` and `GetFrustumProperty()` dereferenced
  a null actor unless the light was a positional spotlight. The cone and
  frustum actors now exist from the first call, so their properties can be
  set before there is a spotlight to show, and reading them no longer reports
  "not a spotlight". A cone that was hidden for a light that stopped being a
  spotlight now comes back when it is one again.
- `vtkProp::GetShaderProperty()` crashed when no rendering backend provides
  `vtkShaderProperty` through the object factory; it now returns null.
