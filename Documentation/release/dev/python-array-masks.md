## Comparisons of VTK arrays in Python give numpy masks

Comparisons of VTK arrays in Python (`a > 250`, `numpy.greater(a, 250)`) give
numpy bool arrays, for every array type, so `a[a > 250]` selects the right
elements. VTK has no bool array, so masks are numpy arrays, not VTK arrays.
Comparisons of partitioned arrays give partitioned arrays of numpy masks.
Comparing an array with `None` gives a bool, so `if array != None:` works.

```python
mask = (rtdata >= 250) & (rtdata <= 300)
rtdata[mask]                   # the values between 250 and 300
```

VTK arrays gain the `&`, `|`, `^` and `~` operators and `divmod()`, and
`VTKStructuredAxisArray` gains comparison operators. `numpy_to_vtk()` and
`numpy_to_vtk_soa()` accept numpy bool arrays, stored as signed char 0 and 1,
so a mask can be assigned to `point_data` and the like.

SOA arrays give numpy's result types in reductions, can be assigned through
boolean and integer indices, and work with `numpy.copyto()`.
