## Python observers no longer lose a pending Python exception

When a Python algorithm's method raised, `vtkPythonAlgorithm` reported the failure
with `vtkErrorMacro` before printing the exception, so `ErrorEvent` observers and the
output window's `MessageEvent` observers ran with the exception still set. A Python
observer without a `CallDataType` cleared it, and Python code in any observer could
have it taken by a weak reference's callback during a garbage collection; either way
the traceback saying why the algorithm failed was never printed.

`vtkPythonCommand` now sets a pending exception aside while it runs a Python observer
and sets it again afterwards.
