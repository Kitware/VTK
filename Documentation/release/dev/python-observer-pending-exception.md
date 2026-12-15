## Python observers no longer lose a pending Python exception

When a Python algorithm's method raised, `vtkPythonAlgorithm` reported the failure
with `vtkErrorMacro` before printing the exception, so `ErrorEvent` observers and the
output window's `MessageEvent` observers ran with the exception still set. A Python
observer without a `CallDataType` cleared it, and Python code in any observer could
have it taken by a weak reference's callback during a garbage collection; either way
the traceback saying why the algorithm failed was never printed.

`vtkPythonCommand` now sets a pending exception aside while it runs a Python observer
and sets it again afterwards.

The exceptions VTK prints from Python callbacks (algorithms, observers, items,
`vtkPythonDataObject` hooks, the archiver) are no longer kept in `sys.last_exc`,
`sys.last_value` and `sys.last_traceback`. Their traceback held the failed method's
frames, and every object those referenced, until another error replaced it: an
algorithm that ran out of memory kept its temporaries, and the memory it had asked
for, after it failed.
