## Input arrays by role

Filters that read arrays from their input now name what each array is for.
`SetInputArrayToProcess(idx, port, connection, association, name)` needs the
meaning of each index from the class's documentation; a filter can now declare
a role for each array it reads, and the arrays are chosen by role:

```cpp
glyph->SetInputArray("orientation", "velocity");
glyph->SetInputArray("color", "Temperature", vtkDataObject::FIELD_ASSOCIATION_CELLS);
glyph->ResetInputArray("orientation"); // back to the active vectors
```

`vtkAlgorithm` gains `GetNumberOfInputArrayRoles()`, `GetInputArrayRole()`,
`GetInputArrayRoleDescription()`, `SetInputArray()`, `ResetInputArray()`,
`GetInputArrayName()` (null while the role's default applies) and
`GetInputArrayAssociation()`, and subclasses declare their roles with the
protected `DeclareInputArray()` in place of setting the default with
`SetInputArrayToProcess()`. The association defaults to
`FIELD_ASSOCIATION_POINTS_THEN_CELLS`, so a name is usually enough. Roles and
indices are two views of the same settings.

In Python every algorithm has an `input_arrays` mapping:

```python
glyph.input_arrays["orientation"] = "velocity"
glyph.input_arrays["color"] = ("Temperature", "cells")
del glyph.input_arrays["orientation"]
glyph.input_arrays = {"scale": "Pressure"}   # set these, reset the rest
threshold = vtkThreshold(input_arrays={"scalars": "Temperature"})
```

It reads back as role → name, `None` while the default applies, and
`describe()` gives each role's description. Filters that declare no roles take
integer keys, the indices `SetInputArrayToProcess()` uses.

Roles are declared by the contouring filters (`vtkContourFilter`,
`vtkFlyingEdges2D/3D`, `vtkSynchronizedTemplates2D/3D` and their grid
variants, `vtkContourGrid`, `vtkContour3DLinearGrid`,
`vtkBandedPolyDataContourFilter`, the discrete flying edges filters),
`vtkThreshold`, `vtkClipDataSet`, `vtkTableBasedClipDataSet`, `vtkGlyph3D`
(and `vtkGlyph2D`: "scale", "orientation", "normals", "color"),
`vtkTensorGlyph`, `vtkTubeFilter`, `vtkRibbonFilter`, `vtkWarpScalar`,
`vtkWarpVector`, `vtkGradientFilter` ("scalars", of any number of components), `vtkCellDerivatives`, `vtkStreamTracer`
and the particle tracers. More filters will follow.
