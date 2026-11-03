# PLY reader preserves custom vertex properties

`vtkPLYReader` now reads additional scalar vertex properties as point-data arrays,
preserving their numeric types. By default, numbered properties such as `scale_0`,
`scale_1`, and `scale_2` become components of an array named `scale`, ordered by
numeric suffix. Properties in a group must have the same numeric type; otherwise
reading fails with an error. Set `GroupNumberedProperties` to false to preserve
each property as a separate single-component array with its original name.
Custom list properties (variable-length lists) remain unsupported.
