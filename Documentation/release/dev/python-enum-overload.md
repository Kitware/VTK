## Python: an enum member picks the overload for its enum type

A method overloaded for an enum and for `int`, such as
`vtkMeshQuality::SetTriangleQualityMeasure(QualityMeasureTypes)` and
`SetTriangleQualityMeasure(int)`, was an ambiguous call when given a member
of the enum, since the member is also an integer. The overload that takes
the enum type is now chosen, so what a getter returns can be set back
(`quality.triangle_quality_measure = quality.triangle_quality_measure`). A
plain integer still takes the `int` overload.
