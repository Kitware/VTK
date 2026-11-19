## vtkMatrix3x3 and vtkMatrix4x4 in Python work more like numpy

- `~m` inverts with `numpy.linalg.inv()` and raises
  `numpy.linalg.LinAlgError` for a singular matrix.
- `m @ v` and `v @ m` accept lists and tuples, so `m @ [x, y, z, 1]`
  transforms a point.
- `m.T` gives the transpose as a new matrix.
- `copy.copy(m)` and `copy.deepcopy(m)` work.
