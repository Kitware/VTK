## Data objects defined in Python

A new data type can be defined in Python by subclassing `vtkPythonDataObject`
(`vtkmodules.vtkFiltersPython`), as `vtkPythonAlgorithm` does for algorithms. It is
a `vtkExternalDataObject`. The
contents live in the subclass's attributes, and the pipeline moves the object
between algorithms like any other data object. Copies, `Initialize()`, the memory
size and printing call the hooks `OnShallowCopy(src)`, `OnDeepCopy(src)`,
`OnInitialize()`, `OnGetActualMemorySize()` and `OnPrintSelf(indent)`.
`NewInstance()` makes an object of the Python class. `vtkExternalDataObject`'s
`Describe`, `ComputeRange`, `GetConvertedDataObjectType` and `ConvertTo` call
`OnDescribe(summary)`, `OnComputeRange(name, association, component)` (a
`(minimum, maximum)` tuple or `None`), `OnGetConvertedDataObjectType()` and
`OnConvertTo(output)`.

`IsDataType(name)` and `GetDataTypeName()` know the Python class and its bases by
name (`"MyData"`) or by module and qualified name (`"mymodule.MyData"`), so an
algorithm can require a Python class as input, and `vtkPassInputTypeAlgorithm`
makes a new output when its input's Python class changes. `IsA()` and
`SafeDownCast()` still know the C++ classes only.

```python
from vtkmodules.vtkFiltersPython import vtkPythonDataObject

class MyData(vtkPythonDataObject):
    def __init__(self, payload=None):
        self.payload = payload

    def OnShallowCopy(self, source):
        self.payload = getattr(source, "payload", None)

    def OnInitialize(self):
        self.payload = None
```
