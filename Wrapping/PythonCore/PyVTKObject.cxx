// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/*-----------------------------------------------------------------------
  The PyVTKObject was created in Oct 2000 by David Gobbi for VTK 3.2.
  Support for weakref added in July 2005 by Prabhu Ramachandran.
  Buffer interface for vtk arrays added in Feb 2008 by Berk Geveci.

  A PyVTKObject is a python object that represents a VTK object.
  The methods are stored in the __dict__ of the associated type objects.
  Each PyVTKObject also has a __dict__ of its own that can be used to
  store arbitrary attributes.

  Memory management is done as follows. Each PyVTKObject has
  an entry along with a smart pointer to its vtkObjectBase in
  the vtkPythonUtil::ObjectMap.  When a PyVTKObject is destructed,
  it is removed along with the smart pointer from the ObjectMap.
-----------------------------------------------------------------------*/

#include "PyVTKObject.h"
#include "PyVTKMethodDescriptor.h"
#include "vtkABINamespace.h"
#include "vtkAbstractBuffer.h"
#include "vtkCollection.h"
#include "vtkDataArray.h"
#include "vtkObjectBase.h"
#include "vtkPythonCommand.h"
#include "vtkPythonUtil.h"
#include "vtkStringFormatter.h"

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <dictobject.h>
#include <sstream>
#include <structmember.h>
#include <unordered_map>

// This will be set to the python type struct for vtkObjectBase
static PyTypeObject* PyVTKObject_Type = nullptr;

// Map from type to original tp_doc, used to restore docstrings when overrides are cancelled.
// If a type is in this map, its current tp_doc was allocated with strdup and must be freed.
// Saves each type's original __doc__ object so it can be restored when an
// override is cancelled.  Values are owned (strong) references.
static std::unordered_map<PyTypeObject*, PyObject*> OriginalDocStrings;

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
PyVTKClass::PyVTKClass(
  PyTypeObject* typeobj, PyMethodDef* methods, const char* classname, vtknewfunc constructor)
{
  this->py_type = typeobj;
  this->py_methods = methods;
  this->vtk_name = classname;
  this->vtk_new = constructor;
}
VTK_ABI_NAMESPACE_END

//------------------------------------------------------------------------------
// Create a Python "override" method
// See the help string below this function for details.
static PyObject* PyVTKClass_override(PyObject* cls, PyObject* type)
{
  PyTypeObject* typeobj = (PyTypeObject*)cls;
  std::string clsName = vtkPythonUtil::StripModuleFromType(typeobj);

  if (PyObject_TypeCheck(type, &PyType_Type))
  {
    PyTypeObject* newtypeobj = (PyTypeObject*)type;
    if (PyType_IsSubtype(newtypeobj, typeobj))
    {
      // Make sure "type" and intermediate classes aren't wrapped classes
      for (PyTypeObject* tp = newtypeobj; tp && tp != typeobj;
           tp =
#if PY_VERSION_HEX >= 0x030A0000
             (PyTypeObject*)PyType_GetSlot(tp, Py_tp_base)
#else
             tp->tp_base
#endif
      )
      {
        const char* tpName = vtkPythonUtil::StripModuleFromType(tp);
        PyVTKClass* c = vtkPythonUtil::FindClass(vtkPythonUtil::VTKClassName(tpName));
        if (c && tp == c->py_type)
        {
          std::string str("method requires overriding with a pure python subclass of ");
          str += clsName;
          str += ", subclassing from VTK C++ subclasses is not allowed.";
          PyErr_SetString(PyExc_TypeError, str.c_str());
          return nullptr;
        }
      }

      // Set the override (use VTKClassName to translate Python name to C++ name
      // for templated classes, whose Python and C++ names differ)
      PyVTKClass* thecls = vtkPythonUtil::FindClass(vtkPythonUtil::VTKClassName(clsName.c_str()));
      if (!thecls)
      {
        std::string str("could not find class ");
        str += clsName;
        PyErr_SetString(PyExc_TypeError, str.c_str());
        return nullptr;
      }
      thecls->py_type = newtypeobj;
      // Store override as an attribute of the old type, to keep a reference to
      // it.  Setting attributes on the (heap) type is the Limited-API-safe
      // equivalent of writing tp_dict directly.
      PyObject_SetAttrString((PyObject*)typeobj, "__override__", type);

      // Copy the override's __doc__ to the base type so that
      // help(BaseType) shows the Python documentation at the top
      // instead of only under __override__.
      PyObject* overrideDoc = PyObject_GetAttrString(type, "__doc__");
      if (overrideDoc && PyUnicode_Check(overrideDoc))
      {
        // Save the original __doc__ on first override for this type
        if (OriginalDocStrings.find(typeobj) == OriginalDocStrings.end())
        {
          OriginalDocStrings[typeobj] = PyObject_GetAttrString((PyObject*)typeobj, "__doc__");
        }
        PyObject_SetAttrString((PyObject*)typeobj, "__doc__", overrideDoc);
      }
      Py_XDECREF(overrideDoc);
    }
    else
    {
      std::string str("method requires a subtype of ");
      str += clsName;
      PyErr_SetString(PyExc_TypeError, str.c_str());
      return nullptr;
    }
  }
  else if (type == Py_None)
  {
    // Clear the override (use VTKClassName for templated classes)
    PyVTKClass* thecls = vtkPythonUtil::FindClass(vtkPythonUtil::VTKClassName(clsName.c_str()));
    if (thecls)
    {
      thecls->py_type = typeobj;
    }
    // Restore the original docstring if it was overridden
    auto it = OriginalDocStrings.find(typeobj);
    if (it != OriginalDocStrings.end())
    {
      if (it->second)
      {
        PyObject_SetAttrString((PyObject*)typeobj, "__doc__", it->second);
        Py_DECREF(it->second);
      }
      OriginalDocStrings.erase(it);
    }
    // Delete the __override__ attribute if it exists
    if (PyObject_DelAttrString((PyObject*)typeobj, "__override__") == -1)
    {
      // Clear the AttributeError that occurs if __override__ doesn't exist
      PyErr_Clear();
    }
  }
  else
  {
    PyErr_SetString(PyExc_TypeError, "method requires a type object or None.");
    return nullptr;
  }

  Py_INCREF(type);
  return type;
}

static PyMethodDef PyVTKClass_override_def = { "override", PyVTKClass_override, METH_CLASS | METH_O,
  "This method can be used to override a VTK class with a Python subclass.\n"
  "The class type passed to override will afterwards be instantiated\n"
  "instead of the type override is called on.\n"
  "For example,\n"
  "\n"
  "class foo(vtk.vtkPoints):\n"
  "  pass\n"
  "vtk.vtkPoints.override(foo)\n"
  "\n"
  "will lead to foo being instantied every time vtkPoints() is called.\n"
  "The main objective of this functionality is to enable developers to\n"
  "extend VTK classes with more pythonic subclasses that contain\n"
  "convenience functionality.\n" };

//------------------------------------------------------------------------------
// Pythonic methods for vtkCollection (append, insert, remove, clear).
// Defined here so they are available to PyVTKClass_Add below.
//------------------------------------------------------------------------------

static PyObject* PyVTKCollection_Append(PyObject* self, PyObject* args)
{
  PyObject* obj;
  if (!PyArg_ParseTuple(args, "O", &obj))
  {
    return nullptr;
  }

  if (!PyVTKObject_Check(obj))
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a VTK object");
    return nullptr;
  }

  vtkCollection* coll = vtkCollection::SafeDownCast(((PyVTKObject*)self)->vtk_ptr);
  vtkObject* item = vtkObject::SafeDownCast(((PyVTKObject*)obj)->vtk_ptr);
  if (!item)
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a vtkObject");
    return nullptr;
  }

  coll->AddItem(item);
  Py_RETURN_NONE;
}

static PyObject* PyVTKCollection_Insert(PyObject* self, PyObject* args)
{
  int index;
  PyObject* obj;
  if (!PyArg_ParseTuple(args, "iO", &index, &obj))
  {
    return nullptr;
  }

  if (!PyVTKObject_Check(obj))
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a VTK object");
    return nullptr;
  }

  vtkCollection* coll = vtkCollection::SafeDownCast(((PyVTKObject*)self)->vtk_ptr);
  vtkObject* item = vtkObject::SafeDownCast(((PyVTKObject*)obj)->vtk_ptr);
  if (!item)
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a vtkObject");
    return nullptr;
  }

  // Python's list.insert(i, x) inserts before position i.
  // vtkCollection::InsertItem(i, x) inserts after position i.
  // Map: insert(i, x) -> InsertItem(i-1, x), with i >= n -> AddItem.
  int n = coll->GetNumberOfItems();
  if (index < 0)
  {
    index += n;
  }
  if (index <= 0)
  {
    coll->InsertItem(-1, item);
  }
  else if (index >= n)
  {
    coll->AddItem(item);
  }
  else
  {
    coll->InsertItem(index - 1, item);
  }
  Py_RETURN_NONE;
}

static PyObject* PyVTKCollection_Remove(PyObject* self, PyObject* args)
{
  PyObject* obj;
  if (!PyArg_ParseTuple(args, "O", &obj))
  {
    return nullptr;
  }

  if (!PyVTKObject_Check(obj))
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a VTK object");
    return nullptr;
  }

  vtkCollection* coll = vtkCollection::SafeDownCast(((PyVTKObject*)self)->vtk_ptr);
  vtkObject* item = vtkObject::SafeDownCast(((PyVTKObject*)obj)->vtk_ptr);
  if (!item)
  {
    PyErr_SetString(PyExc_TypeError, "argument must be a vtkObject");
    return nullptr;
  }

  coll->RemoveItem(item);
  Py_RETURN_NONE;
}

static PyObject* PyVTKCollection_Clear(PyObject* self, PyObject* /*args*/)
{
  vtkCollection* coll = vtkCollection::SafeDownCast(((PyVTKObject*)self)->vtk_ptr);
  coll->RemoveAllItems();
  Py_RETURN_NONE;
}

static PyMethodDef PyVTKCollection_Methods[] = {
  { "append", PyVTKCollection_Append, METH_VARARGS, "Append an item to the collection." },
  { "insert", PyVTKCollection_Insert, METH_VARARGS, "Insert an item at a given index." },
  { "remove", PyVTKCollection_Remove, METH_VARARGS, "Remove the first occurrence of an item." },
  { "clear", PyVTKCollection_Clear, METH_NOARGS, "Remove all items from the collection." },
  { nullptr, nullptr, 0, nullptr },
};

//------------------------------------------------------------------------------
// Member table that conveys the dict and weakref offsets to PyType_FromSpec.
// tp_dictoffset and tp_weaklistoffset cannot be set as PyType_Slot entries,
// but a heap type picks them up from members named __dictoffset__ and
// __weaklistoffset__.
PyMemberDef PyVTKObject_Members[] = { { const_cast<char*>("__dictoffset__"), T_PYSSIZET,
                                        offsetof(PyVTKObject, vtk_dict), READONLY, nullptr },
  { const_cast<char*>("__weaklistoffset__"), T_PYSSIZET, offsetof(PyVTKObject, vtk_weakreflist),
    READONLY, nullptr },
  { nullptr, 0, 0, 0, nullptr } };

//------------------------------------------------------------------------------
PyTypeObject* PyVTKClass_AddHeapType(PyType_Spec* spec, PyObject* base, PyMethodDef* methods,
  const char* classname, vtknewfunc constructor)
{
  PyObject* bases = nullptr;
  if (base)
  {
    bases = PyTuple_Pack(1, base);
    if (!bases)
    {
      return nullptr;
    }
  }
  PyObject* o = PyType_FromSpecWithBases(spec, bases);
  Py_XDECREF(bases);
  if (o == nullptr)
  {
    return nullptr;
  }
  PyTypeObject* pytype = (PyTypeObject*)o;

  // Register in the class map (associates methods and the C++ constructor).
  pytype = vtkPythonUtil::AddClassToMap(pytype, methods, classname, constructor);

  // Pre-register the full type name so GetTypeName can return it under the
  // Limited API without touching tp_name (no-op in the normal build).
  vtkPythonUtil::AddTypeNameToMap(pytype, spec->name);

  // Cache the type object for vtkObjectBase for quick access
  if (PyVTKObject_Type == nullptr && strcmp(classname, "vtkObjectBase") == 0)
  {
    PyVTKObject_Type = pytype;
  }

  // Add special attribute __vtkname__.  Setting attributes on a heap type goes
  // through the type's dict, which is the Limited-API-safe equivalent of the
  // direct tp_dict writes used by PyVTKClass_Add.
  PyObject* s = PyUnicode_FromString(classname);
  PyObject_SetAttrString((PyObject*)pytype, "__vtkname__", s);
  Py_DECREF(s);

  // Add all of the methods
  for (PyMethodDef* meth = methods; meth && meth->ml_name; meth++)
  {
    PyObject* func = PyVTKMethodDescriptor_New(pytype, meth);
    PyObject_SetAttrString((PyObject*)pytype, meth->ml_name, func);
    Py_DECREF(func);
  }

  // Add the override method
  if (strcmp(classname, "vtkObjectBase") == 0)
  {
    PyObject* func = PyDescr_NewClassMethod(pytype, &PyVTKClass_override_def);
    PyObject_SetAttrString((PyObject*)pytype, PyVTKClass_override_def.ml_name, func);
    Py_DECREF(func);
  }

  // Add Pythonic methods to vtkCollection (inherited by all subclasses)
  if (strcmp(classname, "vtkCollection") == 0)
  {
    for (PyMethodDef* meth = PyVTKCollection_Methods; meth->ml_name; meth++)
    {
      PyObject* func = PyVTKMethodDescriptor_New(pytype, meth);
      PyObject_SetAttrString((PyObject*)pytype, meth->ml_name, func);
      Py_DECREF(func);
    }
  }

  return pytype;
}

void PyVTKClass_AddCombinedGetSetDefinitions(PyTypeObject* pytype, PyGetSetDef* getsets)
{
  PyTypeObject* basetype = (PyTypeObject*)PyType_GetSlot(pytype, Py_tp_base);

  // Add all of the getsets
  for (PyGetSetDef* getset = getsets; getset && getset->name; getset++)
  {
    if (getset->get == nullptr)
    {
      // find a getter in superclass
      if (basetype != nullptr)
      {
        auto key = PyUnicode_FromString(getset->name);
        if (auto superGetSet = vtkPythonUtil::FindGetSetDescriptor(basetype, key))
        {
          getset->get = superGetSet->get;
          if (getset->closure)
          {
            static_cast<PyVTKGetSet*>(getset->closure)->get =
              static_cast<PyVTKGetSet*>(superGetSet->closure)->get;
          }
        }
        Py_DECREF(key);
      }
    }
    else if (getset->set == nullptr)
    {
      // find a setter in superclass
      if (basetype != nullptr)
      {
        auto key = PyUnicode_FromString(getset->name);
        if (auto superGetSet = vtkPythonUtil::FindGetSetDescriptor(basetype, key))
        {
          getset->set = superGetSet->set;
          if (getset->closure && superGetSet->closure)
          {
            auto* subClosure = static_cast<PyVTKGetSet*>(getset->closure);
            auto* superClosure = static_cast<PyVTKGetSet*>(superGetSet->closure);
            subClosure->set = superClosure->set;
            subClosure->add = superClosure->add;
            subClosure->propertyName = superClosure->propertyName;
            subClosure->enumNames = superClosure->enumNames;
          }
        }
        Py_DECREF(key);
      }
    }
    PyObject* descr = PyDescr_NewGetSet(pytype, getset);
    PyObject_SetAttrString((PyObject*)pytype, getset->name, descr);
    Py_DECREF(descr);
    // Register so inherited get/set halves can be found by FindGetSetDescriptor.
    vtkPythonUtil::AddGetSetToMap(pytype, getset);
  }
}

//------------------------------------------------------------------------------
int PyVTKObject_Check(PyObject* op)
{
  return PyObject_TypeCheck(op, PyVTKObject_Type);
}

//------------------------------------------------------------------------------
// Object protocol

//------------------------------------------------------------------------------
PyObject* PyVTKObject_String(PyObject* op)
{
  std::ostringstream vtkmsg_with_warning_C4701;
  ((PyVTKObject*)op)->vtk_ptr->Print(vtkmsg_with_warning_C4701);
  vtkmsg_with_warning_C4701.put('\0');
  PyObject* res = PyUnicode_FromString(vtkmsg_with_warning_C4701.str().c_str());
  return res;
}

//------------------------------------------------------------------------------
PyObject* PyVTKObject_Repr(PyObject* op)
{
  PyVTKObject* obj = (PyVTKObject*)op;
  return PyUnicode_FromFormat("<%s(%p) at %p>", vtkPythonUtil::GetTypeNameForObject(op),
    static_cast<void*>(obj->vtk_ptr), static_cast<void*>(obj));
}

//------------------------------------------------------------------------------
int PyVTKObject_Traverse(PyObject* o, visitproc visit, void* arg)
{
  PyVTKObject* self = (PyVTKObject*)o;
  int err = 0;

  // Instances own a reference to their heap type, so the collector must see it
  // to free a type that is only referenced from its own instances.
  Py_VISIT(Py_TYPE(o));

  // Visit the instance dictionary.  Without this, the collector cannot see
  // cycles that pass through an attribute of a wrapped object, and neither
  // the object nor anything it holds is ever freed.
  if (self->vtk_dict)
  {
    err = visit(self->vtk_dict, arg);
  }

  if (self->vtk_observers != nullptr)
  {
    unsigned long* olist = self->vtk_observers;
    while (err == 0 && *olist != 0)
    {
      vtkObject* op = static_cast<vtkObject*>(self->vtk_ptr);
      vtkCommand* c = op->GetCommand(*olist);
      if (c == nullptr)
      {
        // observer is gone, remove from list
        unsigned long* tmp = olist;
        do
        {
          tmp++;
        } while (*tmp != 0);
        *olist = *--tmp;
        *tmp = 0;
      }
      else
      {
        // visit the observer
        vtkPythonCommand* cbc = static_cast<vtkPythonCommand*>(c);
        err = visit(cbc->obj, arg);
        olist++;
      }
    }
  }

  return err;
}

//------------------------------------------------------------------------------
// All wrapped VTK types are heap types, so Py_TPFLAGS_HEAPTYPE cannot tell a
// wrapped type from a Python-defined subclass. A wrapped type carries
// __vtkname__ in its own __dict__, whereas a subclass only inherits it.
// PyType_GetDict is not in the 3.12 Limited API, so use the __dict__ attribute.
static bool PyVTKObject_IsWrappedType(PyTypeObject* pytype)
{
  PyObject* typeDict = PyObject_GetAttrString((PyObject*)pytype, "__dict__");
  const bool isWrappedType = (typeDict && PyMapping_HasKeyString(typeDict, "__vtkname__") == 1);
  Py_XDECREF(typeDict);
  return isWrappedType;
}

//------------------------------------------------------------------------------
PyObject* PyVTKObject_New(PyTypeObject* tp, PyObject* args, PyObject* /*kwds*/)
{
  // Handle SWIG pointer reconstruction: exactly one string argument
  // containing an encoded pointer address.  All other arguments are
  // passed through to tp_init (__init__) by type_call, allowing
  // Python override classes to define rich constructors.
  //
  // This applies only to wrapped VTK types, not to Python-defined subclasses
  // (whose string argument should reach their own __init__).  Since all
  // wrapped types are heap types, Py_TPFLAGS_HEAPTYPE cannot make that
  // distinction; instead a wrapped type is recognized by __vtkname__ in its
  // own dict (a Python subclass merely inherits it).
  if (PyTuple_Size(args) == 1)
  {
    PyObject* o = PyTuple_GetItem(args, 0);
    if (PyUnicode_Check(o))
    {
      if (PyVTKObject_IsWrappedType(tp))
      {
        return vtkPythonUtil::GetObjectFromObject(o, vtkPythonUtil::StripModuleFromType(tp));
      }
    }
  }

  // if PyVTKObject_FromPointer gets nullptr, it creates a new object.
  return PyVTKObject_FromPointer(tp, nullptr, nullptr);
}

//------------------------------------------------------------------------------
int PyVTKObject_Init(PyObject* obj, PyObject* /*args*/, PyObject* kwds)
{
  bool success = true;
  if (kwds != nullptr && PyDict_Size(kwds))
  {
    PyObject *key, *value;
    Py_ssize_t ppos = 0;
    // Walks through every keyword argument and sets the property on the object.
    // Loosely equivalent to this python code with error handling omitted.
    // for key, value in kwargs.items():
    //     setattr(obj, key, value)
    PyTypeObject* tp = Py_TYPE(obj);
    while (PyDict_Next(kwds, &ppos, &key, &value) && success)
    {
      // Check if the key is an existing property.
      bool isProperty = vtkPythonUtil::FindGetSetDescriptor(tp, key) != nullptr;
      if (!isProperty)
      {
        // Python modules can also install a property on a wrapped base type.
        PyObject* descriptor = PyObject_GetAttr(reinterpret_cast<PyObject*>(tp), key);
        if (descriptor)
        {
          isProperty = PyObject_TypeCheck(descriptor, &PyProperty_Type);
          Py_DECREF(descriptor);
        }
        else if (PyErr_ExceptionMatches(PyExc_AttributeError))
        {
          PyErr_Clear();
        }
        else
        {
          return -1;
        }
      }
      if (isProperty)
      {
        // If the setter failed, break.
        if (PyObject_SetAttr(obj, key, value) == -1)
        {
          // Don't try to raise an exception here because it's already raised by PyObject_SetAttr.
          success = false;
        }
      }
      else
      {
        PyObject* utf8StringObj = PyUnicode_AsUTF8String(key);
        std::string keyName = utf8StringObj ? PyBytes_AsString(utf8StringObj) : "(null)";
        Py_XDECREF(utf8StringObj);
        // Raise TypeError for unexpected keyword argument.
        PyErr_SetString(PyExc_TypeError,
          ("Unexpected keyword argument \'" + keyName + "\' for \'" +
            vtkPythonUtil::GetTypeName(tp) + "\' constructor")
            .c_str());
        success = false;
      }
    }
  }
  return success ? 0 : -1;
}

//------------------------------------------------------------------------------
void PyVTKObject_Delete(PyObject* op)
{
  PyVTKObject* self = (PyVTKObject*)op;
  // Instances hold a reference to their (heap) type, taken by PyObject_GC_New.
  PyTypeObject* tp = Py_TYPE(op);

  PyObject_GC_UnTrack(op);

  if (self->vtk_weakreflist != nullptr)
  {
    PyObject_ClearWeakRefs(op);
  }

  // A python object owning a VTK object reference is getting
  // destroyed.  Remove the python object's VTK object reference.
  vtkPythonUtil::RemoveObjectFromMap(op);

  Py_DECREF(self->vtk_dict);
  delete[] self->vtk_observers;
  delete[] self->vtk_buffer;

  PyObject_GC_Del(op);
  // Release the reference to the heap type that PyObject_GC_New took.
  Py_DECREF((PyObject*)tp);
}

//------------------------------------------------------------------------------
// Generic property getter

PyObject* PyVTKObject_GetProperty(PyObject* op, void* methods)
{
  // getter takes no arguments (empty arg tuple)
  PyObject* args = PyTuple_New(0);
  PyObject* result = static_cast<PyVTKGetSet*>(methods)->get(op, args);
  Py_DECREF(args);
  return result;
}

//------------------------------------------------------------------------------
// Generic property setter

int PyVTKObject_SetProperty(PyObject* op, PyObject* value, void* methods)
{
  PyObject* args = PyTuple_Pack(1, value);
  PyObject* result = static_cast<PyVTKGetSet*>(methods)->set(op, args);
  Py_DECREF(args);
  if (result == nullptr)
  {
    return -1;
  }
  Py_DECREF(result);
  return 0;
}

//------------------------------------------------------------------------------
// Setter that splits the value into multiple arguments for the set method

int PyVTKObject_SetPropertyMulti(PyObject* op, PyObject* value, void* methods)
{
  PyObject* args;
  if (PySequence_Check(value) && !PyUnicode_Check(value))
  {
    // if value is sequence, apply its members as arguments
    args = PySequence_Tuple(value);
  }
  else
  {
    // try passing the value as a single argument
    args = PyTuple_Pack(1, value);
  }
  PyObject* result = static_cast<PyVTKGetSet*>(methods)->set(op, args);
  Py_DECREF(args);
  if (result == nullptr)
  {
    return -1;
  }
  Py_DECREF(result);
  return 0;
}

//------------------------------------------------------------------------------
// Setter for Add/RemoveAll sequence properties (e.g. renderer.lights = [l1, l2])

int PyVTKObject_SetPropertySequence(PyObject* op, PyObject* value, void* methods)
{
  PyVTKGetSet* getset = static_cast<PyVTKGetSet*>(methods);

  // First call RemoveAll (stored in 'set') with no arguments
  PyObject* emptyArgs = PyTuple_New(0);
  PyObject* result = getset->set(op, emptyArgs);
  Py_DECREF(emptyArgs);
  if (result == nullptr)
  {
    return -1;
  }
  Py_DECREF(result);

  // Iterate the sequence and call Add (stored in 'add') for each item
  PyObject* seq = PySequence_Fast(value, "expected a sequence");
  if (seq == nullptr)
  {
    return -1;
  }

  Py_ssize_t n = PySequence_Size(seq);
  for (Py_ssize_t i = 0; i < n; i++)
  {
    PyObject* item = PySequence_GetItem(seq, i); // new reference
    PyObject* args = PyTuple_Pack(1, item);
    Py_XDECREF(item);
    result = getset->add(op, args);
    Py_DECREF(args);
    if (result == nullptr)
    {
      Py_DECREF(seq);
      return -1;
    }
    Py_DECREF(result);
  }

  Py_DECREF(seq);
  return 0;
}

//------------------------------------------------------------------------------
// Setter for enum-like properties: accepts string (case-insensitive) or integer

int PyVTKObject_SetPropertyEnum(PyObject* op, PyObject* value, void* methods)
{
  PyVTKGetSet* getset = static_cast<PyVTKGetSet*>(methods);

  if (PyUnicode_Check(value) && getset->enumNames != nullptr)
  {
    const char* strValue = PyUnicode_AsUTF8AndSize(value, nullptr);
    if (strValue == nullptr)
    {
      return -1;
    }

    // Search for a case-insensitive match in enumNames
    const char** names = getset->enumNames;
    const char* matchedName = nullptr;
    for (int i = 0; names[i] != nullptr; i++)
    {
      const char* a = strValue;
      const char* b = names[i];
      while (*a && *b && (tolower((unsigned char)*a) == tolower((unsigned char)*b)))
      {
        a++;
        b++;
      }
      if (*a == '\0' && *b == '\0')
      {
        matchedName = names[i];
        break;
      }
    }

    if (matchedName == nullptr)
    {
      // Build error message listing valid values
      std::string validValues;
      for (int i = 0; names[i] != nullptr; i++)
      {
        if (i > 0)
        {
          validValues += ", ";
        }
        validValues += "'";
        validValues += names[i];
        validValues += "'";
      }
      PyErr_Format(PyExc_ValueError, "invalid value '%s' for %s, valid values are: %s", strValue,
        getset->propertyName, validValues.c_str());
      return -1;
    }

    // Construct method name: "Set" + propertyName + "To" + matchedName
    std::string methodName = "Set";
    methodName += getset->propertyName;
    methodName += "To";
    methodName += matchedName;

    PyObject* result = PyObject_CallMethod(op, methodName.c_str(), nullptr);
    if (result == nullptr)
    {
      return -1;
    }
    Py_DECREF(result);
    return 0;
  }

  // Fall through to integer path
  return PyVTKObject_SetProperty(op, value, methods);
}

//------------------------------------------------------------------------------
// This defines any special attributes of wrapped VTK objects.

static PyObject* PyVTKObject_GetDict(PyObject* op, void*)
{
  PyVTKObject* self = (PyVTKObject*)op;
  Py_INCREF(self->vtk_dict);
  return self->vtk_dict;
}

static PyObject* PyVTKObject_GetThis(PyObject* op, void*)
{
  PyVTKObject* self = (PyVTKObject*)op;
  const char* classname = self->vtk_ptr->GetClassName();
  const char* cp = classname;
  char buf[1024];
  // check to see if classname is a valid python identifier
  if (isalpha(*cp) || *cp == '_')
  {
    do
    {
      cp++;
    } while (isalnum(*cp) || *cp == '_');
  }
  // otherwise, use the pythonic form of the class name
  if (*cp != '\0')
  {
    classname = vtkPythonUtil::StripModuleFromObject(op);
  }
  auto result = vtk::format_to_n(buf, sizeof(buf), "p_{:.500s}", classname);
  *result.out = '\0';
  return PyUnicode_FromString(vtkPythonUtil::ManglePointer(self->vtk_ptr, buf).c_str());
}

PyGetSetDef PyVTKObject_GetSet[] = { { "__dict__", PyVTKObject_GetDict, nullptr,
                                       "Dictionary of attributes set by user.", nullptr },
  { "__this__", PyVTKObject_GetThis, nullptr, "Pointer to the C++ object.", nullptr },
  { nullptr, nullptr, nullptr, nullptr, nullptr } };

//------------------------------------------------------------------------------
// vtkAlgorithm's input_arrays: a mapping from input array role to array,
// implemented in Python (vtkmodules.util.execution_model.InputArrays).  The
// wrapper puts this entry in vtkAlgorithm's own table, so every algorithm
// type inherits it.

static PyObject* PyVTKObject_InputArraysClass()
{
  PyObject* module = PyImport_ImportModule("vtkmodules.util.execution_model");
  if (!module)
  {
    return nullptr;
  }
  PyObject* cls = PyObject_GetAttrString(module, "InputArrays");
  Py_DECREF(module);
  return cls;
}

static PyObject* PyVTKObject_GetInputArrays(PyObject* op, void*)
{
  PyObject* cls = PyVTKObject_InputArraysClass();
  if (!cls)
  {
    return nullptr;
  }
  PyObject* mapping = PyObject_CallFunctionObjArgs(cls, op, nullptr);
  Py_DECREF(cls);
  return mapping;
}

static int PyVTKObject_SetInputArrays(PyObject* op, PyObject* value, void*)
{
  PyObject* mapping = PyVTKObject_GetInputArrays(op, nullptr);
  if (!mapping)
  {
    return -1;
  }
  // Deleting the attribute resets every role; assigning sets the roles given
  // and resets the rest.
  PyObject* result = value ? PyObject_CallMethod(mapping, "assign", "O", value)
                           : PyObject_CallMethod(mapping, "clear", nullptr);
  Py_DECREF(mapping);
  if (!result)
  {
    return -1;
  }
  Py_DECREF(result);
  return 0;
}

PyGetSetDef PyVTKObject_InputArraysGetSet = { "input_arrays", PyVTKObject_GetInputArrays,
  PyVTKObject_SetInputArrays,
  "Input arrays by role, as a mapping: algorithm.input_arrays[\"orientation\"] = "
  "\"velocity\".  See vtkmodules.util.execution_model.InputArrays.\n",
  nullptr };

//------------------------------------------------------------------------------
// The following methods and struct define the "buffer" protocol
// for PyVTKObject, so that python can read from a vtkDataArray or vtkBuffer.
// This is particularly useful for NumPy.

//------------------------------------------------------------------------------
// Convert a VTK type to a python type char (struct module)
static const char* pythonTypeFormat(int t)
{
  const char* b = nullptr;

  switch (t)
  {
    case VTK_CHAR:
      b = "c";
      break;
    case VTK_SIGNED_CHAR:
      b = "b";
      break;
    case VTK_UNSIGNED_CHAR:
      b = "B";
      break;
    case VTK_SHORT:
      b = "h";
      break;
    case VTK_UNSIGNED_SHORT:
      b = "H";
      break;
    case VTK_INT:
      b = "i";
      break;
    case VTK_UNSIGNED_INT:
      b = "I";
      break;
    case VTK_LONG:
      b = "l";
      break;
    case VTK_UNSIGNED_LONG:
      b = "L";
      break;
    case VTK_LONG_LONG:
      b = "q";
      break;
    case VTK_UNSIGNED_LONG_LONG:
      b = "Q";
      break;
    case VTK_FLOAT:
      b = "f";
      break;
    case VTK_DOUBLE:
      b = "d";
      break;
#ifndef VTK_USE_64BIT_IDS
    case VTK_ID_TYPE:
      b = "i";
      break;
#else
    case VTK_ID_TYPE:
      b = "q";
      break;
#endif
  }

  return b;
}

//------------------------------------------------------------------------------
int PyVTKObject_GetBuffer(PyObject* obj, Py_buffer* view, int flags)
{
  PyVTKObject* self = (PyVTKObject*)obj;
  vtkDataArray* da = vtkDataArray::SafeDownCast(self->vtk_ptr);
  if (da && da->HasStandardMemoryLayout())
  {
    void* ptr = da->GetVoidPointer(0); // NOLINT(bugprone-unsafe-functions)
    Py_ssize_t ntuples = da->GetNumberOfTuples();
    int ncomp = da->GetNumberOfComponents();
    int dsize = da->GetDataTypeSize();
    const char* format = pythonTypeFormat(da->GetDataType());
    Py_ssize_t size = ntuples * ncomp * dsize;

    if (da->GetDataType() == VTK_BIT)
    {
      size = (ntuples * ncomp + 7) / 8;
    }

    // start by building a basic "unsigned char" buffer
    if (PyBuffer_FillInfo(view, obj, ptr, size, 0, flags) == -1)
    {
      return -1;
    }
    // check if a dimensioned array was requested
    if (format != nullptr && (flags & PyBUF_ND) != 0)
    {
      // first, build a simple 1D array
      view->itemsize = dsize;
      view->ndim = (ncomp > 1 ? 2 : 1);
      view->format = const_cast<char*>(format);

      {
        if (self->vtk_buffer && self->vtk_buffer[0] != view->ndim)
        {
          delete[] self->vtk_buffer;
          self->vtk_buffer = nullptr;
        }
        if (self->vtk_buffer == nullptr)
        {
          self->vtk_buffer = new Py_ssize_t[2 * view->ndim + 1];
          self->vtk_buffer[0] = view->ndim;
        }
        view->shape = &self->vtk_buffer[1];
        view->strides = &self->vtk_buffer[view->ndim + 1];
      }

      if (view->ndim == 1)
      {
        // simple one-dimensional array
        view->shape[0] = ntuples * ncomp;
        view->strides[0] = view->itemsize;
      }
      else
      {
        // use native C dimension ordering by default
        char order = 'C';
        if ((flags & PyBUF_ANY_CONTIGUOUS) == PyBUF_F_CONTIGUOUS)
        {
          // use fortran ordering only if explicitly requested
          order = 'F';
        }
        // need to allocate space for the strides and shape
        view->shape[0] = ntuples;
        view->shape[1] = ncomp;
        if (order == 'F')
        {
          view->shape[0] = ncomp;
          view->shape[1] = ntuples;
        }
        PyBuffer_FillContiguousStrides(view->ndim, view->shape, view->strides, dsize, order);
      }
    }
    return 0;
  }

  // Check for vtkAbstractBuffer (vtkBuffer<T> template instantiations)
  vtkAbstractBuffer* ab = vtkAbstractBuffer::SafeDownCast(self->vtk_ptr);
  if (ab)
  {
    void* ptr = ab->GetVoidBuffer();
    Py_ssize_t nelements = ab->GetNumberOfElements();
    int dsize = ab->GetDataTypeSize();
    const char* format = pythonTypeFormat(ab->GetDataType());
    Py_ssize_t size = nelements * dsize;

    // start by building a basic "unsigned char" buffer
    if (PyBuffer_FillInfo(view, obj, ptr, size, 0, flags) == -1)
    {
      return -1;
    }
    // check if a dimensioned array was requested
    if (format != nullptr && (flags & PyBUF_ND) != 0)
    {
      // vtkBuffer is always 1D
      view->itemsize = dsize;
      view->ndim = 1;
      view->format = const_cast<char*>(format);

      {
        if (self->vtk_buffer && self->vtk_buffer[0] != view->ndim)
        {
          delete[] self->vtk_buffer;
          self->vtk_buffer = nullptr;
        }
        if (self->vtk_buffer == nullptr)
        {
          self->vtk_buffer = new Py_ssize_t[2 * view->ndim + 1];
          self->vtk_buffer[0] = view->ndim;
        }
        view->shape = &self->vtk_buffer[1];
        view->strides = &self->vtk_buffer[view->ndim + 1];
      }

      view->shape[0] = nelements;
      view->strides[0] = view->itemsize;
    }
    return 0;
  }

  PyErr_Format(
    PyExc_ValueError, "Cannot get a buffer from %s.", vtkPythonUtil::GetTypeNameForObject(obj));
  return -1;
}

//------------------------------------------------------------------------------
void PyVTKObject_ReleaseBuffer(PyObject* obj, Py_buffer* view)
{
  // nothing to do, the caller will decref the obj
  (void)obj;
  (void)view;
}

//------------------------------------------------------------------------------
// Sequence protocol for vtkCollection (inherited by all subclasses)
//------------------------------------------------------------------------------

Py_ssize_t PyVTKObject_AsSequence_Length(PyObject* self)
{
  vtkObjectBase* ob = ((PyVTKObject*)self)->vtk_ptr;
  vtkCollection* coll = vtkCollection::SafeDownCast(ob);
  if (coll)
  {
    return static_cast<Py_ssize_t>(coll->GetNumberOfItems());
  }
  PyErr_SetString(PyExc_TypeError, "object is not a vtkCollection");
  return -1;
}

PyObject* PyVTKObject_AsSequence_GetItem(PyObject* self, Py_ssize_t index)
{
  vtkObjectBase* ob = ((PyVTKObject*)self)->vtk_ptr;
  vtkCollection* coll = vtkCollection::SafeDownCast(ob);
  if (!coll)
  {
    PyErr_SetString(PyExc_TypeError, "object is not a vtkCollection");
    return nullptr;
  }

  // Python normalizes negative indices before calling sq_item,
  // so any remaining negative index is truly out of range.
  Py_ssize_t n = static_cast<Py_ssize_t>(coll->GetNumberOfItems());
  if (index < 0 || index >= n)
  {
    PyErr_SetString(PyExc_IndexError, "index out of range");
    return nullptr;
  }

  vtkObject* item = coll->GetItemAsObject(static_cast<int>(index));
  return vtkPythonUtil::GetObjectFromPointer(item);
}

int PyVTKObject_AsSequence_Contains(PyObject* self, PyObject* value)
{
  vtkObjectBase* ob = ((PyVTKObject*)self)->vtk_ptr;
  vtkCollection* coll = vtkCollection::SafeDownCast(ob);
  if (!coll)
  {
    PyErr_SetString(PyExc_TypeError, "object is not a vtkCollection");
    return -1;
  }

  if (!PyVTKObject_Check(value))
  {
    return 0;
  }

  vtkObjectBase* valObj = ((PyVTKObject*)value)->vtk_ptr;
  vtkObject* vtkObj = vtkObject::SafeDownCast(valObj);
  if (!vtkObj)
  {
    return 0;
  }

  return coll->IsItemPresent(vtkObj) ? 1 : 0;
}

//------------------------------------------------------------------------------
PyObject* PyVTKObject_FromPointer(PyTypeObject* pytype, PyObject* ghostdict, vtkObjectBase* ptr)
{
  // This will be set if we create a new C++ object
  bool created = false;
  std::string classname = vtkPythonUtil::StripModuleFromType(pytype);
  PyVTKClass* cls = nullptr;

  if (ptr)
  {
    // If constructing from an existing C++ object, use its actual class
    classname = ptr->GetClassName();
    cls = vtkPythonUtil::FindClass(classname.c_str());
  }

  if (cls == nullptr)
  {
    // Use the vtkname of the supplied class type
    PyObject* s = PyObject_GetAttrString((PyObject*)pytype, "__vtkname__");
    if (s)
    {
      PyObject* tmp = PyUnicode_AsUTF8String(s);
      if (tmp)
      {
        Py_DECREF(s);
        s = tmp;
      }
      const char* vtkname_classname = PyBytes_AsString(s);
      if (vtkname_classname == nullptr)
      {
        Py_DECREF(s);
        return nullptr;
      }
      classname = vtkname_classname;
      Py_DECREF(s);
    }
    cls = vtkPythonUtil::FindClass(classname.c_str());
    if (cls == nullptr)
    {
      PyErr_Format(PyExc_ValueError, "internal error, unknown VTK class %.200s", classname.c_str());
      return nullptr;
    }
  }

  if (!ptr)
  {
    // Create a new instance of this class since we were not given one.
    if (cls->vtk_new)
    {
      ptr = cls->vtk_new();
      if (!ptr)
      {
        // The vtk_new() method returns null when a factory class has no
        // implementation (i.e. cannot provide a concrete class instance.)
        // NotImplementedError indicates a pure virtual method call.
        PyErr_SetString(
          PyExc_NotImplementedError, "no concrete implementation exists for this class");
        return nullptr;
      }

      // Check if the VTK object already has a Python object
      // (e.g. vtk_new() might return a singleton instance)
      PyObject* obj = vtkPythonUtil::FindObject(ptr);
      if (obj)
      {
        ptr->Delete();
        return obj;
      }

      // flag to indicate that the VTK object is a new instance
      created = true;

      // Check the type of the newly-created object
      const char* newclassname = ptr->GetClassName();
      if (std::string(newclassname) != classname)
      {
        PyVTKClass* newclass = vtkPythonUtil::FindClass(newclassname);
        if (newclass)
        {
          classname = newclassname;
          cls = newclass;
        }
      }
    }
    else
    {
      PyErr_SetString(PyExc_TypeError, "this is an abstract class and cannot be instantiated");
      return nullptr;
    }
  }

  // Honor factory/override registration for wrapped types, but keep the exact
  // type the caller asked for when it is a Python subclass.
  if (PyVTKObject_IsWrappedType(pytype))
  {
    // To support factory New methods, use the object's actual class
    pytype = cls->py_type;
  }
  // PyObject_GC_New below takes a reference to the (heap) type on behalf of the
  // instance; PyVTKObject_Delete releases it.

  // Create a new dict unless object is being resurrected from a ghost
  PyObject* pydict = ghostdict;
  if (pydict)
  {
    Py_INCREF(pydict);
  }
  else
  {
    pydict = PyDict_New();
  }

  PyVTKObject* self = PyObject_GC_New(PyVTKObject, pytype);

  self->vtk_ptr = ptr;
  self->vtk_flags = 0;
  self->vtk_class = cls;
  self->vtk_dict = pydict;
  self->vtk_buffer = nullptr;
  self->vtk_observers = nullptr;
  self->vtk_weakreflist = nullptr;

  PyObject_GC_Track((PyObject*)self);

  // A python object owning a VTK object reference is getting
  // created.  Add the python object's VTK object reference.
  vtkPythonUtil::AddObjectToMap((PyObject*)self, ptr);

  // The hash now owns a reference so we can free ours.
  if (created)
  {
    ptr->Delete();
  }
  else if (ghostdict == nullptr && (initproc)PyType_GetSlot(pytype, Py_tp_init) != nullptr)
  {
    initproc tp_init = (initproc)PyType_GetSlot(pytype, Py_tp_init);
    // For checking if Python __init__ call modifies the C++ object
    vtkObject* checkptr = vtkObject::SafeDownCast(ptr);
    vtkMTimeType checktime = 0;
    if (checkptr)
    {
      checktime = checkptr->vtkObject::GetMTime();
    }
    // Call __init__(self)
    PyObject* arglist = Py_BuildValue("()");
    int res = tp_init((PyObject*)self, arglist, nullptr);
    Py_DECREF(arglist);
    if (res < 0)
    {
      Py_DECREF(self);
      self = nullptr;
    }
    else if (checkptr && checktime < checkptr->vtkObject::GetMTime())
    {
      // If the C++ object already existed within VTK, and the Python object
      // is being created right now, then we don't want the creation of the
      // Python object to cause changes to object attributes that were already
      // set by the C++ VTK code.  For example, if we're getting the output
      // dataset from a C++ VTK filter, we don't want any C++ attributes of
      // the dataset to change when the Python part of the dataset object is
      // created and initialized.
      std::string message = "Python method ";
      message += vtkPythonUtil::GetTypeName(pytype);
      message += ".__init__() ";
      message += "unexpectedly modified pre-existing C++ base object ";
      message += checkptr->GetObjectDescription();
      message += ".";
      PyErr_WarnEx(PyExc_RuntimeWarning, message.c_str(), 1);
    }
  }

  return (PyObject*)self;
}

vtkObjectBase* PyVTKObject_GetObject(PyObject* obj)
{
  return ((PyVTKObject*)obj)->vtk_ptr;
}

void PyVTKObject_AddObserver(PyObject* obj, unsigned long id)
{
  unsigned long* olist = ((PyVTKObject*)obj)->vtk_observers;
  unsigned long n = 0;
  if (olist == nullptr)
  {
    olist = new unsigned long[8];
    ((PyVTKObject*)obj)->vtk_observers = olist;
  }
  else
  {
    // count the number of items
    while (olist[n] != 0)
    {
      n++;
    }
    // check if n+1 is a power of two (base allocation is 8)
    unsigned long m = n + 1;
    if (m >= 8 && (n & m) == 0)
    {
      unsigned long* tmp = olist;
      olist = new unsigned long[2 * m];
      for (unsigned long i = 0; i < n; i++)
      {
        olist[i] = tmp[i];
      }
      delete[] tmp;
      ((PyVTKObject*)obj)->vtk_observers = olist;
    }
  }
  olist[n++] = id;
  olist[n] = 0;
}

unsigned int PyVTKObject_GetFlags(PyObject* obj)
{
  return ((PyVTKObject*)obj)->vtk_flags;
}

void PyVTKObject_SetFlag(PyObject* obj, unsigned int flag, int val)
{
  if (val)
  {
    ((PyVTKObject*)obj)->vtk_flags |= flag;
  }
  else
  {
    ((PyVTKObject*)obj)->vtk_flags &= ~flag;
  }
}
