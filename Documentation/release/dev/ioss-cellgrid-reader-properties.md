## vtkIOSSCellGridReader: field grouping accessors no longer throw

A new `vtkIOSSCellGridReader` lost the database properties `vtkIOSSReader`'s
constructor sets, so `GetGroupNumericVectorFieldComponents()`,
`GetGroupAlphabeticVectorFieldComponents()` and `GetFieldSuffixSeparator()`
threw an uncaught exception (ending the process in Python) until the matching
setter was called. They now return the values the reader uses: the defaults of the
IOSS library, which group the numbered components of a field.
