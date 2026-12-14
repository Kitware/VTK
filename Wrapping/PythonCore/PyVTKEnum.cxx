// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "PyVTKEnum.h"
#include "vtkABINamespace.h"
#include "vtkPythonUtil.h"

#include <cstddef>

//------------------------------------------------------------------------------
// C API

//------------------------------------------------------------------------------
// Add a wrapped enum type
PyTypeObject* PyVTKEnum_Add(PyTypeObject* pytype, const char* name)
{
#if PY_VERSION_HEX < 0x030A0000
  // do not allow direct instantiation
  pytype->tp_new = nullptr;
#endif
  vtkPythonUtil::AddEnumToMap(pytype, name);
  return pytype;
}

//------------------------------------------------------------------------------
PyObject* PyVTKEnum_New(PyTypeObject* pytype, int val)
{
  if (!pytype)
  {
    // The `pytype` argument is `Py*_TypeNew()` from the wrapper's codegen. If
    // it is `nullptr`, it set an error message. Avoid crashing later on
    // `nullptr` and return early here so that its error message may be
    // surfaced.
    return nullptr;
  }
  // our enums are subtypes of Python's int() type
  PyObject* args = Py_BuildValue("(i)", val);
  newfunc longNew = (newfunc)PyType_GetSlot(&PyLong_Type, Py_tp_new);
  PyObject* obj = longNew(pytype, args, nullptr);
  Py_DECREF(args);
  return obj;
}
