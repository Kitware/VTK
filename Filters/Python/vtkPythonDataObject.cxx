// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkPython.h" // Must be first

#include "vtkPythonDataObject.h"

#include "vtkDataObjectSummary.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkObjectFactory.h"
#include "vtkPythonUtil.h"
#include "vtkSmartPyObject.h"

#include <sstream>
#include <string>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkPythonDataObject);

namespace
{
// Report and clear a Python exception raised by a hook: the traceback first, so
// that no exception is set while observers of the error (Python ones too) run.
void ReportPythonError(vtkPythonDataObject* self, const char* hook)
{
  if (PyErr_Occurred() != nullptr)
  {
    PyErr_PrintEx(0); // not kept in sys.last_exc: it would keep the frames alive
  }
  vtkErrorWithObjectMacro(self, "Failure when calling method: \"" << hook << "\"");
}

// Keeps the Python exception being raised, if any, while the GIL holder makes other
// calls into Python (finding the class while an error about a failed hook is
// reported), and raises it again afterwards. Called with the GIL held.
class KeepPythonError
{
public:
  KeepPythonError() { PyErr_Fetch(&this->Type, &this->Value, &this->Traceback); }
  ~KeepPythonError() { PyErr_Restore(this->Type, this->Value, this->Traceback); }
  KeepPythonError(const KeepPythonError&) = delete;
  KeepPythonError& operator=(const KeepPythonError&) = delete;

private:
  PyObject* Type = nullptr;
  PyObject* Value = nullptr;
  PyObject* Traceback = nullptr;
};

// The text of a Python str, or false if `obj` is null or not a str. PyUnicode_AsUTF8
// is not in the limited API before Python 3.13, so the text is copied out of the
// UTF-8 encoded bytes instead. Called with the GIL held.
bool TextOf(PyObject* obj, std::string& text)
{
  if (!obj)
  {
    return false;
  }
  vtkSmartPyObject bytes(PyUnicode_AsUTF8String(obj));
  const char* data = bytes ? PyBytes_AsString(bytes) : nullptr;
  if (!data)
  {
    return false;
  }
  text = data;
  return true;
}

// The Python object of `self` and the hook `name` of its class, or false if the
// class defines none (a vtkPythonDataObject made in C++ defines none). Called
// with the GIL held.
bool FindHook(vtkPythonDataObject* self, const char* name, vtkSmartPyObject& method)
{
  vtkSmartPyObject pyself(vtkPythonUtil::GetObjectFromPointer(self));
  if (!pyself)
  {
    PyErr_Clear();
    return false;
  }
  method.TakeReference(PyObject_GetAttrString(pyself, name));
  if (!method)
  {
    PyErr_Clear();
    return false;
  }
  return PyCallable_Check(method) != 0;
}

// Call the hook `name` with `arg` (an object, or none). Its result, or null if
// there is no hook or it raised (reported).
vtkSmartPyObject CallHook(
  vtkPythonDataObject* self, const char* name, vtkObjectBase* arg, bool withArg)
{
  vtkSmartPyObject method;
  if (!FindHook(self, name, method))
  {
    return vtkSmartPyObject();
  }
  vtkSmartPyObject result;
  if (withArg)
  {
    vtkSmartPyObject pyarg(vtkPythonUtil::GetObjectFromPointer(arg));
    vtkSmartPyObject args(PyTuple_Pack(1, pyarg.GetPointer()));
    result.TakeReference(PyObject_Call(method, args, nullptr));
  }
  else
  {
    vtkSmartPyObject args(PyTuple_New(0));
    result.TakeReference(PyObject_Call(method, args, nullptr));
  }
  if (!result)
  {
    ReportPythonError(self, name);
  }
  return result;
}
}

//------------------------------------------------------------------------------
vtkPythonDataObject::vtkPythonDataObject() = default;

//------------------------------------------------------------------------------
vtkPythonDataObject::~vtkPythonDataObject() = default;

//------------------------------------------------------------------------------
void vtkPythonDataObject::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "PythonClassName: " << this->GetPythonClassName() << endl;
  if (!Py_IsInitialized())
  {
    return;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  vtkSmartPyObject method;
  if (!FindHook(this, "OnPrintSelf", method))
  {
    return;
  }
  std::ostringstream text;
  text << indent;
  vtkSmartPyObject pyindent(PyUnicode_FromString(text.str().c_str()));
  vtkSmartPyObject args(PyTuple_Pack(1, pyindent.GetPointer()));
  vtkSmartPyObject result(PyObject_Call(method, args, nullptr));
  std::string printed;
  if (TextOf(result, printed))
  {
    os << printed;
  }
  else
  {
    ReportPythonError(this, "OnPrintSelf");
  }
}

//------------------------------------------------------------------------------
void vtkPythonDataObject::FindPythonClass()
{
  if (this->PythonClassFound || !Py_IsInitialized())
  {
    return;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  KeepPythonError keep;
  vtkSmartPyObject pyself(vtkPythonUtil::GetObjectFromPointer(this));
  PyTypeObject* cppType = vtkPythonUtil::FindClassTypeObject("vtkPythonDataObject");
  if (!pyself || !cppType)
  {
    PyErr_Clear();
    return;
  }
  PyTypeObject* type = Py_TYPE(pyself.GetPointer());
  // A wrapper of the C++ class itself: the object was made in C++ and has no
  // Python class yet, so look again next time rather than cache that.
  if (type == cppType)
  {
    return;
  }
  this->PythonClassFound = true;
  this->PythonTypeNames.clear();
  vtkSmartPyObject mro(PyObject_GetAttrString(reinterpret_cast<PyObject*>(type), "__mro__"));
  const Py_ssize_t count = (mro && PyTuple_Check(mro)) ? PyTuple_Size(mro) : 0;
  for (Py_ssize_t i = 0; i < count; ++i)
  {
    // A borrowed reference.
    PyObject* base = PyTuple_GetItem(mro, i);
    // The Python classes only: the C++ ones are IsA()'s.
    if (!PyType_Check(base) || reinterpret_cast<PyTypeObject*>(base) == cppType ||
      !PyType_IsSubtype(reinterpret_cast<PyTypeObject*>(base), cppType))
    {
      continue;
    }
    vtkSmartPyObject name(PyObject_GetAttrString(base, "__name__"));
    vtkSmartPyObject qualname(PyObject_GetAttrString(base, "__qualname__"));
    vtkSmartPyObject module(PyObject_GetAttrString(base, "__module__"));
    std::string nameText, qualnameText, moduleText;
    if (!TextOf(name, nameText) || !TextOf(qualname, qualnameText) || !TextOf(module, moduleText))
    {
      continue;
    }
    std::string typeName = moduleText + "." + qualnameText;
    if (base == reinterpret_cast<PyObject*>(type))
    {
      this->PythonClassName = nameText;
      this->PythonTypeName = typeName;
    }
    // A name that is also a wrapped C++ class's means that class.
    if (!vtkPythonUtil::FindClassTypeObject(nameText.c_str()))
    {
      this->PythonTypeNames.emplace_back(nameText);
    }
    this->PythonTypeNames.emplace_back(std::move(typeName));
  }
  PyErr_Clear();
}

//------------------------------------------------------------------------------
bool vtkPythonDataObject::IsDataType(const char* name)
{
  if (!name)
  {
    return false;
  }
  if (this->IsA(name))
  {
    return true;
  }
  this->FindPythonClass();
  for (const auto& typeName : this->PythonTypeNames)
  {
    if (typeName == name)
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
const char* vtkPythonDataObject::GetDataTypeName()
{
  this->FindPythonClass();
  return this->PythonTypeName.empty() ? "vtkPythonDataObject" : this->PythonTypeName.c_str();
}

//------------------------------------------------------------------------------
const char* vtkPythonDataObject::GetPythonClassName()
{
  this->FindPythonClass();
  return this->PythonClassName.empty() ? "vtkPythonDataObject" : this->PythonClassName.c_str();
}

//------------------------------------------------------------------------------
std::string vtkPythonDataObject::GetObjectDescription() const
{
  std::string description = this->Superclass::GetObjectDescription();
  const std::string cppName = this->GetClassName();
  const char* pythonName = const_cast<vtkPythonDataObject*>(this)->GetPythonClassName();
  if (description.compare(0, cppName.size(), cppName) == 0)
  {
    description.replace(0, cppName.size(), pythonName);
  }
  return description;
}

//------------------------------------------------------------------------------
vtkObjectBase* vtkPythonDataObject::NewInstanceInternal() const
{
  if (Py_IsInitialized())
  {
    vtkPythonScopeGilEnsurer gilEnsurer;
    auto* self = const_cast<vtkPythonDataObject*>(this);
    vtkSmartPyObject pyself(vtkPythonUtil::GetObjectFromPointer(self));
    if (pyself)
    {
      PyObject* type = reinterpret_cast<PyObject*>(Py_TYPE(pyself.GetPointer()));
      vtkSmartPyObject made(PyObject_CallObject(type, nullptr));
      if (made)
      {
        vtkObjectBase* instance = vtkPythonUtil::GetPointerFromObject(made, "vtkPythonDataObject");
        if (instance)
        {
          // The caller owns the reference NewInstance returns; the Python
          // wrapper keeps the class and attributes while the object lives.
          instance->Register(nullptr);
          return instance;
        }
      }
      // Report it, and make a vtkPythonDataObject: see the header.
      if (PyErr_Occurred() != nullptr)
      {
        PyErr_PrintEx(0); // not kept in sys.last_exc: it would keep the frames alive
      }
      vtkErrorWithObjectMacro(self,
        "NewInstance: calling the Python class with no arguments failed; made a "
        "vtkPythonDataObject instead");
    }
    else
    {
      PyErr_Clear();
    }
  }
  return vtkPythonDataObject::New();
}

//------------------------------------------------------------------------------
void vtkPythonDataObject::Initialize()
{
  this->Superclass::Initialize();
  if (Py_IsInitialized())
  {
    vtkPythonScopeGilEnsurer gilEnsurer;
    CallHook(this, "OnInitialize", nullptr, false);
  }
}

//------------------------------------------------------------------------------
void vtkPythonDataObject::ShallowCopy(vtkDataObject* src)
{
  this->Superclass::ShallowCopy(src);
  if (src && Py_IsInitialized())
  {
    vtkPythonScopeGilEnsurer gilEnsurer;
    CallHook(this, "OnShallowCopy", src, true);
  }
}

//------------------------------------------------------------------------------
void vtkPythonDataObject::DeepCopy(vtkDataObject* src)
{
  this->Superclass::DeepCopy(src);
  if (src && Py_IsInitialized())
  {
    vtkPythonScopeGilEnsurer gilEnsurer;
    CallHook(this, "OnDeepCopy", src, true);
  }
}

//------------------------------------------------------------------------------
unsigned long vtkPythonDataObject::GetActualMemorySize()
{
  unsigned long size = this->Superclass::GetActualMemorySize();
  if (Py_IsInitialized())
  {
    vtkPythonScopeGilEnsurer gilEnsurer;
    vtkSmartPyObject result = CallHook(this, "OnGetActualMemorySize", nullptr, false);
    if (result)
    {
      unsigned long more = PyLong_AsUnsignedLong(result);
      if (PyErr_Occurred())
      {
        ReportPythonError(this, "OnGetActualMemorySize");
      }
      else
      {
        size += more;
      }
    }
  }
  return size;
}

//------------------------------------------------------------------------------
bool vtkPythonDataObject::Describe(vtkDataObjectSummary* summary)
{
  if (!summary || !Py_IsInitialized())
  {
    return false;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  vtkSmartPyObject result = CallHook(this, "OnDescribe", summary, true);
  return result && PyObject_IsTrue(result) == 1;
}

//------------------------------------------------------------------------------
bool vtkPythonDataObject::ComputeRange(
  const char* name, int association, int component, double range[2])
{
  if (!name || !Py_IsInitialized())
  {
    return false;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  vtkSmartPyObject method;
  if (!FindHook(this, "OnComputeRange", method))
  {
    return false;
  }
  vtkSmartPyObject args(Py_BuildValue("(sii)", name, association, component));
  vtkSmartPyObject result;
  result.TakeReference(PyObject_Call(method, args, nullptr));
  if (!result)
  {
    ReportPythonError(this, "OnComputeRange");
    return false;
  }
  if (result.GetPointer() == Py_None)
  {
    return false;
  }
  if (!PyArg_ParseTuple(result, "dd", &range[0], &range[1]))
  {
    ReportPythonError(this, "OnComputeRange");
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
int vtkPythonDataObject::GetConvertedDataObjectType()
{
  if (!Py_IsInitialized())
  {
    return -1;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  vtkSmartPyObject result = CallHook(this, "OnGetConvertedDataObjectType", nullptr, false);
  if (!result)
  {
    return -1;
  }
  const long type = PyLong_AsLong(result);
  if (PyErr_Occurred())
  {
    ReportPythonError(this, "OnGetConvertedDataObjectType");
    return -1;
  }
  return static_cast<int>(type);
}

//------------------------------------------------------------------------------
bool vtkPythonDataObject::ConvertTo(vtkDataObject* output)
{
  if (!output || !Py_IsInitialized())
  {
    return false;
  }
  vtkPythonScopeGilEnsurer gilEnsurer;
  vtkSmartPyObject result = CallHook(this, "OnConvertTo", output, true);
  return result && PyObject_IsTrue(result) == 1;
}

//------------------------------------------------------------------------------
vtkPythonDataObject* vtkPythonDataObject::GetData(vtkInformation* info)
{
  return info ? vtkPythonDataObject::SafeDownCast(info->Get(DATA_OBJECT())) : nullptr;
}

//------------------------------------------------------------------------------
vtkPythonDataObject* vtkPythonDataObject::GetData(vtkInformationVector* v, int i)
{
  return vtkPythonDataObject::GetData(v->GetInformationObject(i));
}
VTK_ABI_NAMESPACE_END
