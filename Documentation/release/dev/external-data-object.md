## Data objects whose contents a library outside VTK owns

`vtkExternalDataObject` (`CommonDataModel`) is an abstract data object for data
that VTK's data objects cannot hold without copying or losing something: a library
subclasses it, and its own algorithms and mappers read the contents. VTK sees the
object's life (new instances, shallow copies, `Initialize()`, the information) and
asks it for what its own machinery needs:

- `Describe(vtkDataObjectSummary*)`: kind, bounds, element counts per association
  and the arrays a user can choose, for array menus, color maps and camera resets.
  Summaries of pieces merge (`vtkDataObjectSummary::Merge`).
- `ComputeRange(name, association, component, range)`: an array's range on request.
- `GetConvertedDataObjectType()` and `ConvertTo(output)`: the data as a VTK data
  object, which `vtkExternalDataToDataObject` (`FiltersCore`) gives to VTK's own
  filters, views and writers.

Every subclass has the type id `VTK_EXTERNAL_DATA_OBJECT`. `vtkDataObject` has two
new methods for types that are not C++ classes: `IsDataType(name)`, which executives
now check input and output types with, and `GetDataTypeName()`; by default they are
`IsA()` and `GetClassName()`. `vtkPassInputTypeAlgorithm` makes a new output when its
input's data type changes.
