# Build polygonal meshes from rows of point IDs in Python

In a Python build with NumPy, each row of a rectangular integer array can define
a cell in `vtkPolyData`. For example, two triangles can share an edge:

```python
mesh = vtkPolyData(points=points, polys=[[0, 1, 2], [1, 3, 2]])
```

The same syntax works for assignment and for `verts`, `lines` and `strips`.
VTK uses fixed-size cell storage with implicit offsets, with 32-bit point IDs
when they fit; a contiguous NumPy array of 32-bit IDs or of `vtkIdType` is used
without a copy. The getter returns the usual `vtkCellArray`. Supply a `vtkCellArray` with explicit offsets when
the cells have different numbers of points.
