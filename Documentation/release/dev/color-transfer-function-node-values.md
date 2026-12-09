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
