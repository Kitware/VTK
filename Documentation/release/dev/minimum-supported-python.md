# Minimum Python synchronization

* The minimum supported Python for VTK is now 3.8.
  Python 3.4 does not support `PyModuleDef_Slots` which is how VTK now
  initializes its modules.
  Python 3.5 does not support f-strings which are now used extensively in VTK's
  Python code.
  Python 3.6 and 3.7 crash with the initialization APIs that VTK now uses.
