# PLY reader preserves custom vertex properties

`vtkPLYReader` now reads additional scalar vertex properties as point-data arrays,
preserving their numeric types. By default, numbered properties such as `scale_0`,
`scale_1`, and `scale_2` become components of an array named `scale`, ordered by
numeric suffix. A numbered property is renamed even without siblings, so
`field_1` alone becomes an array named `field`. If a group's properties have
different numeric types or its name is already used, the reader warns and
reads them as separate arrays. Set `GroupNumberedProperties` to false to
preserve each property as a separate single-component array with its
original name.
Custom list properties (variable-length lists) remain unsupported.
