# Minimum Python synchronization

* The minimum supported Python for VTK is now 3.7.
  Python 3.4 does not support `PyModuleDef_Slots` which is how VTK now
  initializes its modules.
  Python 3.5 does not support f-strings which are now used extensively in VTK's
  Python code.
  Python 3.6 crashes with the initialization APIs that VTK now uses.
