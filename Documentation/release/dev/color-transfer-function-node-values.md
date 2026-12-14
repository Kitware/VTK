## Read and set all of a color transfer function's nodes at once

`vtkColorTransferFunction` has `SetNodeValues()` and `GetNodeValues()`, like
`vtkPiecewiseFunction`. They hold every node as six values, x, r, g, b,
midpoint and sharpness, so you can copy a color map to another function
without losing nondefault midpoints and sharpness:

```python
copy = vtkColorTransferFunction(node_values=source.node_values)
```

Setting the nodes replaces all of them and sorts them by x. When
`AllowDuplicateScalars` is off, the last node given at an x is kept, as with
`AddRGBPoint()`. Invalid values leave the nodes unchanged, and setting the
nodes the function already has does not modify it.

In Python, the `node_values` constructor keyword and property setter also
accept nodes written as `(value, (r, g, b))` or
`(value, (r, g, b), midpoint, sharpness)`. A mapping can name the `value`, `rgb`,
`midpoint` and `sharpness` fields. A single node can be assigned directly,
and a sequence can mix tuples and mappings.
Omitting midpoint or sharpness uses its `AddRGBPoint()` default of 0.5 or 0.0.
The RGB field accepts a case-insensitive `vtkNamedColors` name, a normalized
triple, a `vtkColor3d` or `vtkColor3f`,
or a `vtkColor3ub` whose byte channels are converted to the unit range.

```python
colors = vtkColorTransferFunction(node_values=[
    (-1, "SteelBlue"),
    dict(value=0, rgb=(0.9, 0.9, 0.9), midpoint=0.25, sharpness=0.75),
    ( 1, (0.8, 0.2, 0.1)),
])
```

The RGB properties `nan_color`, `below_range_color` and `above_range_color`
accept the same inputs. The four-channel lookup-table properties with those
names accept RGBA tuples and `vtkColor4ub`, including its alpha byte. For
string inputs they take the RGBA value from `vtkNamedColors`.

Reading `colors.node_values` returns a flat tuple with all six values per node.
