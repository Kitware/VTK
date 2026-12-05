## VTK arrays speak DLPack

VTK arrays whose values are in one buffer (AOS arrays, single-component SOA
arrays and device arrays) now implement `__dlpack__` and `__dlpack_device__`,
so `torch.from_dlpack(array)`, `numpy.from_dlpack(array)`,
`torch.asarray(array)` and the like give a view of the array's memory, with
the array's shape, on the host or on a GPU. Other arrays, such as implicit
arrays and SOA arrays of several components, have no `__dlpack__` and convert
through `__array__` as before.

Error messages of `vtkmodules.util.dlpack_support` give the Python class name
of templated arrays, not their mangled C++ name.
