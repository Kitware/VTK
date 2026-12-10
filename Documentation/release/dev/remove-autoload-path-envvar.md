## Remove `VTK_AUTOLOAD_PATH`

`vtkObjectFactory` no longer supports loading dynamic object factories from
`VTK_AUTOLOAD_PATH`. This is an ancient feature that was recently rediscovered
and the security implications are difficult to quantify. Publicly available
usage is at least a decade old. If you're using this functionality, please
bring your use case to [VTK Discourse](https://discourse.vtk.org) to discuss
alternatives.
