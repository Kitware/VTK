// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkPythonUtil.h"
#include "vtkABINamespace.h"
#include "vtkPythonOverload.h"

#include "PyVTKMethodDescriptor.h"

#include "vtkCallbackCommand.h"
#include "vtkObject.h"
#include "vtkPythonCommand.h"
#ifdef Py_LIMITED_API
#include "vtkSmartPyObject.h"
#endif
#include "vtkStringFormatter.h"
#include "vtkStringScanner.h"
#include "vtkSystemIncludes.h"
#include "vtkVariant.h"
#include "vtkWeakPointer.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// for uintptr_t
#ifdef _MSC_VER
#include <stddef.h>
#else
#include <cstdint>
#endif

// Py_HashPointer became public in 3.13; _Py_HashPointer is the older private
// spelling.  Neither is reliably part of the Limited API (in practice the
// headers keep Py_HashPointer in the CPython-only section), so under the
// Limited API always use a local replica of CPython's pointer hash.
#if defined(Py_LIMITED_API)
#define VTK_PYTHON_NEED_HASHPOINTER
#elif PY_VERSION_HEX >= 0x030D0000
#define PY_HASHPOINTER Py_HashPointer
#else
#define PY_HASHPOINTER _Py_HashPointer
#endif

#ifdef VTK_PYTHON_NEED_HASHPOINTER
static inline Py_hash_t vtkPythonHashPointer(const void* p)
{
  size_t y = (size_t)p;
  // bottom bits of a pointer are usually zero; rotate them up
  y = (y >> 4) | (y << (8 * sizeof(void*) - 4));
  Py_hash_t x = (Py_hash_t)y;
  return (x == -1) ? -2 : x;
}
#define PY_HASHPOINTER vtkPythonHashPointer
#endif

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
// A ghost object, can be used to recreate a deleted PyVTKObject
class PyVTKObjectGhost
{
public:
  PyVTKObjectGhost()
    : vtk_class(nullptr)
    , vtk_dict(nullptr)
    , observer_tag(0)
  {
  }

  vtkWeakPointerBase vtk_ptr;
  PyTypeObject* vtk_class;
  PyObject* vtk_dict;
  // DeleteEvent observer tag; 0 if vtk_ptr is not a vtkObject.
  unsigned long observer_tag;
};

//------------------------------------------------------------------------------
// There are six maps associated with the Python wrappers

// Map VTK objects to python objects (this is also the cornerstone
// of the vtk/python garbage collection system, because it contains
// exactly one pointer reference for each VTK object known to python)
class vtkPythonObjectMap
  : public std::map<vtkObjectBase*, std::pair<PyObject*, std::atomic<int32_t>>>
{
public:
  ~vtkPythonObjectMap();

  void add(vtkObjectBase* key, PyObject* value);
  // Returns true if the last entry for the key was erased.
  bool remove(vtkObjectBase* key);
};

// Guards ObjectMap and GhostMap in free-threaded Python.  In other builds this
// does nothing, because the GIL is always held when the maps are used.
// Never run Python code, release a VTK reference, or remove an observer while
// holding it: all of these can re-enter the functions that take it.
#ifdef Py_GIL_DISABLED
class vtkPythonObjectMapLock
{
public:
  vtkPythonObjectMapLock()
    : Lock(Mutex())
  {
  }

private:
  static std::mutex& Mutex()
  {
    static std::mutex mutex;
    return mutex;
  }
  std::scoped_lock<std::mutex> Lock;
};
#else
class vtkPythonObjectMapLock
{
};
#endif

// Call Delete instead of relying on vtkSmartPointer, so that crashes
// caused by deletion are easier to follow in the debug stack trace
vtkPythonObjectMap::~vtkPythonObjectMap()
{
  iterator i;
  for (i = this->begin(); i != this->end(); ++i)
  {
    for (int j = 0; j < i->second.second; ++j)
    {
      i->first->Delete();
    }
  }
}

void vtkPythonObjectMap::add(vtkObjectBase* key, PyObject* value)
{
  iterator i = this->find(key);
  if (i == this->end())
  {
    (*this)[key] = std::make_pair(value, 1);
  }
  else
  {
    i->second.first = value;
    ++i->second.second;
  }
}

bool vtkPythonObjectMap::remove(vtkObjectBase* key)
{
  iterator i = this->find(key);
  if (i != this->end() && !--i->second.second)
  {
    this->erase(i);
    return true;
  }
  return false;
}

// Keep weak pointers to VTK objects that python no longer has
// references to.  Python keeps the python 'dict' for VTK objects
// even when they pass leave the python realm, so that if those
// VTK objects come back, their 'dict' can be restored to them.
// The dicts of VTK objects that have been deleted are tossed away,
// either by a DeleteEvent observer or, for ghosts that have no such
// observer, by checking their weak pointers when a new ghost is added.
class vtkPythonGhostMap : public std::map<vtkObjectBase*, PyVTKObjectGhost>
{
public:
  // Ghosts that have no DeleteEvent observer to evict them
  std::set<vtkObjectBase*> Unobserved;

  // Move the ghost for ptr out of the map.  The caller then owns its
  // references to vtk_class and vtk_dict.
  bool take(vtkObjectBase* ptr, PyVTKObjectGhost& ghost)
  {
    iterator i = this->find(ptr);
    if (i == this->end())
    {
      return false;
    }
    ghost = i->second;
    this->Unobserved.erase(ptr);
    this->erase(i);
    return true;
  }
};

// Keep track of all the VTK classes that python knows about.
class vtkPythonClassMap : public std::map<std::string, PyVTKClass>
{
};

// Map the Pythonic class names to the ones given by GetClassName().
// These differ only for templated classes derived from vtkObjectBase,
// where GetClassName() returns typeid(T).name() which in general is
// not a valid Python name.
class vtkPythonClassNameMap : public std::map<std::string, std::string>
{
};

// Like the ClassMap, for types not derived from vtkObjectBase.
class vtkPythonSpecialTypeMap : public std::map<std::string, PyVTKSpecialType>
{
};

// Keep track of all the C++ namespaces that have been wrapped.
class vtkPythonNamespaceMap : public std::map<std::string, PyObject*>
{
};

// Keep track of all the C++ enums that have been wrapped.
class vtkPythonEnumMap : public std::map<std::string, PyTypeObject*>
{
};

// Keep track of all the VTK-Python extension modules
class vtkPythonModuleList : public std::vector<std::string>
{
};

// Keep track of all vtkPythonCommand instances.
class vtkPythonCommandList : public std::vector<vtkWeakPointer<vtkPythonCommand>>
{
public:
  ~vtkPythonCommandList()
  {
    iterator iter;
    for (iter = this->begin(); iter != this->end(); ++iter)
    {
      if (iter->GetPointer())
      {
        iter->GetPointer()->obj = nullptr;
        iter->GetPointer()->ThreadState = nullptr;
      }
    }
  }
  void findAndErase(vtkPythonCommand* ptr)
  {
    this->erase(std::remove(this->begin(), this->end(), ptr), this->end());
  }
};

//------------------------------------------------------------------------------
// The singleton for vtkPythonUtil

static vtkPythonUtil* vtkPythonMap = nullptr;

// destructs the singleton when python exits
void vtkPythonUtilDelete()
{
  delete vtkPythonMap;
  vtkPythonMap = nullptr;
}

// constructs the singleton
void vtkPythonUtilCreateIfNeeded()
{
  if (vtkPythonMap == nullptr)
  {
    vtkPythonMap = new vtkPythonUtil();
    Py_AtExit(vtkPythonUtilDelete);
  }
}

//------------------------------------------------------------------------------
vtkPythonUtil::vtkPythonUtil()
{
  this->ObjectMap = new vtkPythonObjectMap;
  this->GhostMap = new vtkPythonGhostMap;
  this->ClassMap = new vtkPythonClassMap;
  this->ClassNameMap = new vtkPythonClassNameMap;
  this->SpecialTypeMap = new vtkPythonSpecialTypeMap;
  this->NamespaceMap = new vtkPythonNamespaceMap;
  this->EnumMap = new vtkPythonEnumMap;
  this->ModuleList = new vtkPythonModuleList;
  this->PythonCommandList = new vtkPythonCommandList;
}

//------------------------------------------------------------------------------
vtkPythonUtil::~vtkPythonUtil()
{
  delete this->ObjectMap;
  delete this->GhostMap;
  delete this->ClassMap;
  delete this->ClassNameMap;
  delete this->SpecialTypeMap;
  delete this->NamespaceMap;
  delete this->EnumMap;
  delete this->ModuleList;
  delete this->PythonCommandList;
}

//------------------------------------------------------------------------------
void vtkPythonUtil::Initialize()
{
  // create the singleton
  vtkPythonUtilCreateIfNeeded();
  // create our custom MethodDescriptor type
  PyVTKMethodDescriptor_ClassNew();
}

//------------------------------------------------------------------------------
bool vtkPythonUtil::IsInitialized()
{
  return (vtkPythonMap != nullptr);
}

//------------------------------------------------------------------------------
void vtkPythonUtil::RegisterPythonCommand(vtkPythonCommand* cmd)
{
  if (cmd)
  {
    vtkPythonMap->PythonCommandList->push_back(cmd);
  }
}

//------------------------------------------------------------------------------
void vtkPythonUtil::UnRegisterPythonCommand(vtkPythonCommand* cmd)
{
  if (cmd && vtkPythonMap)
  {
    vtkPythonMap->PythonCommandList->findAndErase(cmd);
  }
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::AddSpecialTypeToMap(
  PyTypeObject* pytype, PyMethodDef* methods, PyMethodDef* constructors, vtkcopyfunc copyfunc)
{
  const char* classname = vtkPythonUtil::StripModuleFromType(pytype);

  // lets make sure it isn't already there
  vtkPythonSpecialTypeMap::iterator i = vtkPythonMap->SpecialTypeMap->find(classname);
  if (i == vtkPythonMap->SpecialTypeMap->end())
  {
    i = vtkPythonMap->SpecialTypeMap->insert(i,
      vtkPythonSpecialTypeMap::value_type(
        classname, PyVTKSpecialType(pytype, methods, constructors, copyfunc)));
  }

  return i->second.py_type;
}

//------------------------------------------------------------------------------
PyVTKSpecialType* vtkPythonUtil::FindSpecialType(const char* classname)
{
  if (vtkPythonMap)
  {
    vtkPythonSpecialTypeMap::iterator it = vtkPythonMap->SpecialTypeMap->find(classname);

    if (it != vtkPythonMap->SpecialTypeMap->end())
    {
      return &it->second;
    }
  }

  return nullptr;
}

//------------------------------------------------------------------------------
// Fired from vtkObject::DeleteEvent on a ghosted object's C++ destruction.
// Evicts the ghost so any Python state pinned via the saved __dict__ is
// released immediately, instead of leaking until the next ghost-creation
// sweep happens to run.
void vtkPythonUtil::GhostDeleteCallback(vtkObject*, unsigned long, void* clientData, void*)
{
  // During Python finalization, ~vtkPythonUtil's destructor cascade can
  // destroy C++ objects whose DeleteEvent we observe here. Calling the
  // Python C API at that point is unsafe -- the runtime is being torn down.
  // The GhostMap will be released by ~vtkPythonUtil shortly anyway, so doing
  // nothing here is safe.
  if (!vtkPythonMap || Py_IsInitialized() == 0)
  {
    return;
  }
  vtkObjectBase* ptr = static_cast<vtkObjectBase*>(clientData);
  vtkPythonScopeGilEnsurer gilEnsurer(true);
  PyVTKObjectGhost ghost;
  {
    [[maybe_unused]] vtkPythonObjectMapLock lock;
    vtkPythonMap->GhostMap->take(ptr, ghost);
  }
  // DECREF after unlocking: the cascade can re-enter VTK Python
  Py_XDECREF((PyObject*)ghost.vtk_class);
  Py_XDECREF(ghost.vtk_dict);
}

//------------------------------------------------------------------------------
// Called when a ghost's DeleteEvent observer is destroyed.  This happens
// after GhostDeleteCallback has evicted the ghost, or when FindObject
// resurrects the ghost, or when other code removes the observer.  In the
// last case the ghost is still in the map with its observer_tag set, and
// since it can no longer be evicted by GhostDeleteCallback,
// RemoveObjectFromMap must check it.
void vtkPythonUtil::GhostObserverDeleteCallback(void* clientData)
{
  if (!vtkPythonMap || Py_IsInitialized() == 0)
  {
    return;
  }
  vtkObjectBase* ptr = static_cast<vtkObjectBase*>(clientData);
  vtkPythonScopeGilEnsurer gilEnsurer(true);
  [[maybe_unused]] vtkPythonObjectMapLock lock;
  vtkPythonGhostMap::iterator i = vtkPythonMap->GhostMap->find(ptr);
  if (i != vtkPythonMap->GhostMap->end() && i->second.observer_tag != 0)
  {
    i->second.observer_tag = 0;
    vtkPythonMap->GhostMap->Unobserved.insert(ptr);
  }
}

//------------------------------------------------------------------------------
void vtkPythonUtil::AddObjectToMap(PyObject* obj, vtkObjectBase* ptr)
{
#ifdef VTKPYTHONDEBUG
  vtkGenericWarningMacro("Adding an object to map ptr = " << ptr);
#endif

  ((PyVTKObject*)obj)->vtk_ptr = ptr;
  ptr->Register(nullptr);
#if defined(Py_GIL_DISABLED) && PY_VERSION_HEX >= 0x030E0000
  PyUnstable_EnableTryIncRef(obj);
#endif
  {
    [[maybe_unused]] vtkPythonObjectMapLock lock;
    vtkPythonMap->ObjectMap->add(ptr, obj);
  }

#ifdef VTKPYTHONDEBUG
  vtkGenericWarningMacro("Added object to map obj= " << obj << " " << ptr);
#endif
}

//------------------------------------------------------------------------------
void vtkPythonUtil::RemoveObjectFromMap(PyObject* obj)
{
  PyVTKObject* pobj = (PyVTKObject*)obj;

#ifdef VTKPYTHONDEBUG
  vtkGenericWarningMacro("Deleting an object from map obj = " << pobj << " " << pobj->vtk_ptr);
#endif

  if (!vtkPythonMap)
  {
    return;
  }

  // check for customized class or dict
  bool customized =
    pobj->vtk_class->py_type != Py_TYPE((PyObject*)pobj) || PyDict_Size(pobj->vtk_dict);

  vtkWeakPointerBase wptr;
  bool erased = false;
  {
    [[maybe_unused]] vtkPythonObjectMapLock lock;
    if (!vtkPythonMap->ObjectMap->count(pobj->vtk_ptr))
    {
      return;
    }
    if (customized)
    {
      wptr = pobj->vtk_ptr;
    }
    erased = vtkPythonMap->ObjectMap->remove(pobj->vtk_ptr);
  }

  // Remove the reference to the object. This must be done *after* removing it
  // from the map, because a callback which reacts when the reference is dropped
  // might call RemoveObjectFromMap as well.
  pobj->vtk_ptr->Delete();

  // if the VTK object still exists, then make a ghost
  if (!erased || !wptr.GetPointer())
  {
    return;
  }

  // List of attrs to be deleted
  std::vector<PyObject*> delList;

  {
    [[maybe_unused]] vtkPythonObjectMapLock lock;
    vtkPythonGhostMap* ghosts = vtkPythonMap->GhostMap;

    // Another thread may have wrapped the object again, or destroyed it
    if (vtkPythonMap->ObjectMap->count(pobj->vtk_ptr) || !wptr.GetPointer())
    {
      return;
    }

    // Erase a ghost and save its attrs for deletion
    auto discard = [&](vtkObjectBase* key)
    {
      PyVTKObjectGhost ghost;
      if (ghosts->take(key, ghost))
      {
        delList.push_back((PyObject*)ghost.vtk_class);
        delList.push_back(ghost.vtk_dict);
      }
    };

    // Erase ghosts of VTK objects that have been deleted.  Ghosts with a
    // DeleteEvent observer are evicted by GhostDeleteCallback, so only the
    // others need to be checked.  Checking every ghost each time a ghost
    // is added would make the cost quadratic in the number of ghosts.
    auto u = ghosts->Unobserved.begin();
    while (u != ghosts->Unobserved.end())
    {
      vtkPythonGhostMap::iterator i = ghosts->find(*u++);
      if (i != ghosts->end() && !i->second.vtk_ptr.GetPointer())
      {
        discard(i->first);
      }
    }

    // A ghost at this address can only belong to a deleted object, because
    // FindObject consumes a live ghost when its object is wrapped again.
    discard(pobj->vtk_ptr);

    // Add this new ghost to the map
    PyVTKObjectGhost& g = (*ghosts)[pobj->vtk_ptr];
    g.vtk_ptr = wptr;
    g.vtk_class = Py_TYPE((PyObject*)pobj);
    g.vtk_dict = pobj->vtk_dict;
    Py_INCREF((PyObject*)g.vtk_class);
    Py_INCREF(g.vtk_dict);

    // AddObserver only exists on vtkObject, so non-vtkObject vtkObjectBase
    // ghosts are checked by the sweep above instead.
    if (vtkObject* vobj = vtkObject::SafeDownCast(pobj->vtk_ptr))
    {
      vtkNew<vtkCallbackCommand> cmd;
      cmd->SetCallback(&vtkPythonUtil::GhostDeleteCallback);
      cmd->SetClientData(pobj->vtk_ptr);
      cmd->SetClientDataDeleteCallback(&vtkPythonUtil::GhostObserverDeleteCallback);
      g.observer_tag = vobj->AddObserver(vtkCommand::DeleteEvent, cmd);
    }
    else
    {
      ghosts->Unobserved.insert(pobj->vtk_ptr);
    }
  }

  // Delete attrs of erased objects.  Must be done at the end.
  for (size_t j = 0; j < delList.size(); j++)
  {
    Py_DECREF(delList[j]);
  }
}

//------------------------------------------------------------------------------
PyObject* vtkPythonUtil::FindObject(vtkObjectBase* ptr)
{
  if (!ptr || !vtkPythonMap)
  {
    Py_INCREF(Py_None);
    return Py_None;
  }

  PyVTKObjectGhost ghost;
  {
    [[maybe_unused]] vtkPythonObjectMapLock lock;
    vtkPythonObjectMap::iterator i = vtkPythonMap->ObjectMap->find(ptr);
    if (i != vtkPythonMap->ObjectMap->end())
    {
      PyObject* obj = i->second.first;
#if defined(Py_GIL_DISABLED) && PY_VERSION_HEX >= 0x030E0000
      // fails if another thread is deallocating the wrapper
      if (PyUnstable_TryIncRef(obj))
      {
        return obj;
      }
#else
      Py_INCREF(obj);
      return obj;
#endif
    }

    // search weak list for object, resurrect if it is there
    if (!vtkPythonMap->GhostMap->take(ptr, ghost))
    {
      return nullptr;
    }
  }

  PyObject* obj = nullptr;
  if (ghost.vtk_ptr.GetPointer())
  {
    // Detach the delete observer since the ghost is consumed, otherwise it
    // would fire later on this same C++ object's eventual destruction.
    if (ghost.observer_tag)
    {
      if (vtkObject* vobj = vtkObject::SafeDownCast(ptr))
      {
        vobj->RemoveObserver(ghost.observer_tag);
      }
    }
    obj = PyVTKObject_FromPointer(ghost.vtk_class, ghost.vtk_dict, ptr);
  }
  Py_DECREF((PyObject*)ghost.vtk_class);
  Py_DECREF(ghost.vtk_dict);

  return obj;
}

//------------------------------------------------------------------------------
PyObject* vtkPythonUtil::GetObjectFromPointer(vtkObjectBase* ptr)
{
  PyObject* obj = vtkPythonUtil::FindObject(ptr);

  if (obj == nullptr)
  {
    // create a new object
    PyVTKClass* vtkclass = nullptr;
    vtkPythonClassMap::iterator k = vtkPythonMap->ClassMap->find(ptr->GetClassName());
    if (k != vtkPythonMap->ClassMap->end())
    {
      vtkclass = &k->second;
    }

    // if the class was not in the map, then find the nearest base class
    // that is, and associate ptr->GetClassName() with that base class
    if (vtkclass == nullptr)
    {
      const char* classname = ptr->GetClassName();
      vtkclass = vtkPythonUtil::FindNearestBaseClass(ptr);
      if (!vtkclass)
      {
        return PyErr_Format(PyExc_TypeError, "no wrapped base class for %s", classname);
      }
      vtkPythonClassMap::iterator i = vtkPythonMap->ClassMap->find(classname);
      if (i == vtkPythonMap->ClassMap->end())
      {
        vtkPythonMap->ClassMap->insert(i, vtkPythonClassMap::value_type(classname, *vtkclass));
      }
    }

    obj = PyVTKObject_FromPointer(vtkclass->py_type, nullptr, ptr);
  }

  return obj;
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::PythonicClassName(const char* classname)
{
  const char* cp = classname;

  /* check for non-alphanumeric chars */
  if (isalpha(*cp) || *cp == '_')
  {
    do
    {
      cp++;
    } while (isalnum(*cp) || *cp == '_');
  }

  if (*cp != '\0')
  {
    /* look up class and get its pythonic name */
    PyTypeObject* pytype = vtkPythonUtil::FindBaseTypeObject(classname);
    if (pytype)
    {
      classname = vtkPythonUtil::StripModuleFromType(pytype);
    }
  }

  return classname;
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::VTKClassName(const char* pyname)
{
  if (vtkPythonMap && pyname != nullptr)
  {
    vtkPythonClassNameMap::iterator it = vtkPythonMap->ClassNameMap->find(pyname);
    if (it != vtkPythonMap->ClassNameMap->end())
    {
      return it->second.c_str();
    }
  }

  return pyname;
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::StripModule(const char* tpname)
{
  const char* cp = tpname;
  const char* strippedname = tpname;
  while (*cp != '\0')
  {
    if (*cp++ == '.')
    {
      strippedname = cp;
    }
  }
  return strippedname;
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::StripModuleFromType(PyTypeObject* pytype)
{
  return vtkPythonUtil::StripModule(vtkPythonUtil::GetTypeName(pytype));
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::StripModuleFromObject(PyObject* ob)
{
  return vtkPythonUtil::StripModuleFromType(Py_TYPE(ob));
}

//------------------------------------------------------------------------------
#ifdef Py_LIMITED_API
// Only needed for the Limited API: the regular build reads tp_name directly.
// Cache of type names for wrapped VTK types.  Under the Limited API tp_name is
// not accessible, and PyType_GetName returns a str whose UTF-8 buffer would
// dangle once released, so names are cached here and the stable c_str() is
// returned.  Wrapped types are pre-registered with their full
// (module-qualified) name by AddTypeNameToMap at type-creation time and, being
// static per-module type objects, are never destroyed, so their entries and
// the pointers returned for them stay valid for the lifetime of the process.
//
// Other types (e.g. Python subclasses) are not entered into this map: unlike
// wrapped types they are ordinary heap types that user code can create and
// destroy at any time, and a freed type's address can be reused by a later,
// unrelated type, which would make a cached entry keyed by that address wrong.
// GetTypeName instead derives their name fresh on every call (see below).
//
// Unlike the other static maps in this file (ObjectMap, GhostMap, ...), which
// rely on the GIL and are not safe for a free-threaded (no-GIL) build, access
// to this map is additionally guarded by its own mutex.  Each entry is written
// at most once (at type-creation), and std::map never relocates or erases an
// existing entry on insertion of another, so a c_str() returned after
// releasing the lock stays valid for the lifetime of the process.
static std::map<PyTypeObject*, std::string>* vtkPythonTypeNameMap = nullptr;
static std::mutex& vtkPythonTypeNameMapMutex()
{
  static std::mutex mutex;
  return mutex;
}
#endif

int vtkPythonUtil::AddToScope(PyObject* scope, const char* name, PyObject* value)
{
  // A module/namespace scope is a dict; a class scope is a type object whose
  // tp_dict cannot be written directly under the Limited API, so use attribute
  // assignment (which goes through the type's dict) instead.
  if (PyDict_Check(scope))
  {
    return PyDict_SetItemString(scope, name, value);
  }
  return PyObject_SetAttrString(scope, name, value);
}

void vtkPythonUtil::AddTypeNameToMap(PyTypeObject* pytype, const char* name)
{
#ifdef Py_LIMITED_API
  std::scoped_lock<std::mutex> lock(vtkPythonTypeNameMapMutex());
  if (vtkPythonTypeNameMap == nullptr)
  {
    vtkPythonTypeNameMap = new std::map<PyTypeObject*, std::string>();
  }
  vtkPythonTypeNameMap->emplace(pytype, name ? name : "");
#else
  (void)pytype;
  (void)name;
#endif
}

const char* vtkPythonUtil::GetTypeName(PyTypeObject* pytype)
{
#ifdef Py_LIMITED_API
  {
    std::scoped_lock<std::mutex> lock(vtkPythonTypeNameMapMutex());
    if (vtkPythonTypeNameMap != nullptr)
    {
      auto it = vtkPythonTypeNameMap->find(pytype);
      if (it != vtkPythonTypeNameMap->end())
      {
        return it->second.c_str();
      }
    }
  }

  // Not a pre-registered wrapped type (e.g. a Python subclass): derive the
  // name from PyType_GetName on every call rather than caching it, since such
  // a type can be destroyed at any time (see vtkPythonTypeNameMap above).
  // This is the bare __name__, which matches what tp_name holds for such
  // types in the normal build.  All callers consume the returned pointer
  // immediately, so a thread_local buffer is sufficient to keep it alive.
  static thread_local std::string name;
  name.clear();
  vtkSmartPyObject tname = PyType_GetName(pytype);
  if (tname)
  {
    const char* s = PyUnicode_AsUTF8AndSize(tname, nullptr);
    if (s)
    {
      name = s;
    }
  }
  return name.c_str();
#else
  return pytype->tp_name;
#endif
}

//------------------------------------------------------------------------------
const char* vtkPythonUtil::GetTypeNameForObject(PyObject* ob)
{
  return vtkPythonUtil::GetTypeName(Py_TYPE(ob));
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::AddClassToMap(
  PyTypeObject* pytype, PyMethodDef* methods, const char* classname, vtknewfunc constructor)
{
  // lets make sure it isn't already there
  vtkPythonClassMap::iterator i = vtkPythonMap->ClassMap->find(classname);
  if (i == vtkPythonMap->ClassMap->end())
  {
    i = vtkPythonMap->ClassMap->insert(i,
      vtkPythonClassMap::value_type(
        classname, PyVTKClass(pytype, methods, classname, constructor)));

    // if Python type name differs from VTK ClassName, store in ClassNameMap
    // (this only occurs for templated classes, due to their GetClassName()
    // implementation in their type macro in vtkSetGet.h)
    const char* pyname = vtkPythonUtil::StripModuleFromType(pytype);
    if (strcmp(pyname, classname) != 0)
    {
      vtkPythonMap->ClassNameMap->insert(
        vtkPythonMap->ClassNameMap->end(), vtkPythonClassNameMap::value_type(pyname, classname));
    }
  }

  return i->second.py_type;
}

//------------------------------------------------------------------------------
PyVTKClass* vtkPythonUtil::FindClass(const char* classname)
{
  if (vtkPythonMap)
  {
    vtkPythonClassMap::iterator it = vtkPythonMap->ClassMap->find(classname);
    if (it != vtkPythonMap->ClassMap->end())
    {
      return &it->second;
    }
  }

  return nullptr;
}

//------------------------------------------------------------------------------
// this is a helper function to find the nearest base class for an
// object whose class is not in the ClassDict
PyVTKClass* vtkPythonUtil::FindNearestBaseClass(vtkObjectBase* ptr)
{
  PyVTKClass* nearestbase = nullptr;
  int maxdepth = 0;
  int depth;

  for (vtkPythonClassMap::iterator classes = vtkPythonMap->ClassMap->begin();
       classes != vtkPythonMap->ClassMap->end(); ++classes)
  {
    PyVTKClass* pyclass = &classes->second;

    if (ptr->IsA(pyclass->vtk_name))
    {
      PyTypeObject* base =
#if PY_VERSION_HEX >= 0x030A0000
        (PyTypeObject*)PyType_GetSlot(pyclass->py_type, Py_tp_base)
#else
        pyclass->py_type->tp_base
#endif
        ;
      // count the hierarchy depth for this class
      for (depth = 0; base != nullptr; depth++)
      {
#if PY_VERSION_HEX >= 0x030A0000
        base = (PyTypeObject*)PyType_GetSlot(base, Py_tp_base);
#else
        base = base->tp_base;
#endif
      }
      // we want the class that is furthest from vtkObjectBase
      if (depth > maxdepth)
      {
        maxdepth = depth;
        nearestbase = pyclass;
      }
    }
  }

  return nearestbase;
}

//------------------------------------------------------------------------------
vtkObjectBase* vtkPythonUtil::GetPointerFromObject(PyObject* obj, const char* result_type)
{
  vtkObjectBase* ptr;

  // convert Py_None to nullptr every time
  if (obj == Py_None)
  {
    return nullptr;
  }

  // check to ensure it is a vtk object
  if (!PyVTKObject_Check(obj))
  {
    obj = PyObject_GetAttrString(obj, "__vtk__");
    if (obj)
    {
      PyObject* arglist = Py_BuildValue("()");
      PyObject* result = PyObject_Call(obj, arglist, nullptr);
      Py_DECREF(arglist);
      Py_DECREF(obj);
      if (result == nullptr)
      {
        return nullptr;
      }
      if (!PyVTKObject_Check(result))
      {
        PyErr_SetString(PyExc_TypeError, "__vtk__() doesn't return a VTK object");
        Py_DECREF(result);
        return nullptr;
      }
      else
      {
        ptr = ((PyVTKObject*)result)->vtk_ptr;
        Py_DECREF(result);
      }
    }
    else
    {
#ifdef VTKPYTHONDEBUG
      vtkGenericWarningMacro("Object " << obj << " is not a VTK object!!");
#endif
      PyErr_SetString(PyExc_TypeError, "method requires a VTK object");
      return nullptr;
    }
  }
  else
  {
    ptr = ((PyVTKObject*)obj)->vtk_ptr;
  }

#ifdef VTKPYTHONDEBUG
  vtkGenericWarningMacro("Checking into obj " << obj << " ptr = " << ptr);
#endif

  if (ptr->IsA(result_type))
  {
#ifdef VTKPYTHONDEBUG
    vtkGenericWarningMacro("Got obj= " << obj << " ptr= " << ptr << " " << result_type);
#endif
    return ptr;
  }
  else
  {
    char error_string[2048];
#ifdef VTKPYTHONDEBUG
    vtkGenericWarningMacro("vtk bad argument, type conversion failed.");
#endif
    auto result = vtk::format_to_n(error_string, sizeof(error_string),
      "method requires a {:.500s}, a {:.500s} was provided.",
      vtkPythonUtil::PythonicClassName(result_type),
      vtkPythonUtil::PythonicClassName(ptr->GetClassName()));
    *result.out = '\0';
    PyErr_SetString(PyExc_TypeError, error_string);
    return nullptr;
  }
}

//----------------
// union of long int and pointer
union vtkPythonUtilPointerUnion
{
  void* p;
  uintptr_t l;
};

//----------------
// union of long int and pointer
union vtkPythonUtilConstPointerUnion
{
  const void* p;
  uintptr_t l;
};

//------------------------------------------------------------------------------
PyObject* vtkPythonUtil::GetObjectFromObject(PyObject* arg, const char* type)
{
  union vtkPythonUtilPointerUnion u;
  PyObject* tmp = nullptr;

  if (PyUnicode_Check(arg))
  {
    tmp = PyUnicode_AsUTF8String(arg);
    arg = tmp;
  }

  if (PyBytes_Check(arg))
  {
    vtkObjectBase* ptr;
    char* ptrText = PyBytes_AsString(arg);
    const auto text = std::string_view(ptrText);
    std::string_view typeCheck;
    auto lAndTypeResult = vtk::scan<unsigned long long, std::string_view>(text, "_{:x}_{:s}");
    if (lAndTypeResult)
    {
      std::tie(u.l, typeCheck) = lAndTypeResult->values();
    }
    else
    {
      auto lResult = vtk::scan<unsigned long long>(text, "Addr=0x{:x}");
      if (lResult)
      {
        u.l = lResult->value();
      }
      else
      {
        auto pResult = vtk::scan<void*>(text, "{:p}");
        if (pResult)
        {
          u.p = pResult->value();
        }
        else
        {
          Py_XDECREF(tmp);
          PyErr_SetString(PyExc_ValueError, "could not extract address from argument string");
          return nullptr;
        }
      }
    }
    ptr = static_cast<vtkObjectBase*>(u.p);

    if (!ptr->IsA(type))
    {
      char error_string[2048];
      auto result = vtk::format_to_n(error_string, sizeof(error_string),
        "method requires a {:.500s} address, a {:.500s} address was provided.", type,
        ptr->GetClassName());
      *result.out = '\0';
      Py_XDECREF(tmp);
      PyErr_SetString(PyExc_TypeError, error_string);
      return nullptr;
    }

    Py_XDECREF(tmp);
    return vtkPythonUtil::GetObjectFromPointer(ptr);
  }

  Py_XDECREF(tmp);
  PyErr_SetString(PyExc_TypeError, "method requires a string argument");
  return nullptr;
}

//------------------------------------------------------------------------------
void* vtkPythonUtil::GetPointerFromSpecialObject(
  PyObject* obj, const char* result_type, PyObject** newobj)
{
  if (vtkPythonMap == nullptr)
  {
    PyErr_SetString(PyExc_TypeError, "method requires a vtkPythonMap");
    return nullptr;
  }

  const char* object_type = vtkPythonUtil::StripModuleFromObject(obj);

  // do a lookup on the desired type
  vtkPythonSpecialTypeMap::iterator it = vtkPythonMap->SpecialTypeMap->find(result_type);
  if (it != vtkPythonMap->SpecialTypeMap->end())
  {
    PyVTKSpecialType* info = &it->second;

    // first, check if object is the desired type
    if (PyObject_TypeCheck(obj, info->py_type))
    {
      return ((PyVTKSpecialObject*)obj)->vtk_ptr;
    }

    // try to construct the special object from the supplied object
    PyObject* sobj = nullptr;

    PyMethodDef* meth = vtkPythonOverload::FindConversionMethod(info->vtk_constructors, obj);

    // If a constructor signature exists for "obj", call it
    if (meth && meth->ml_meth)
    {
      PyObject* args = PyTuple_Pack(1, obj);
      PyObject* func = PyCFunction_New(meth, nullptr);
      if (func)
      {
        sobj = PyObject_Call(func, args, nullptr);
        Py_DECREF(func);
      }
      Py_DECREF(args);
    }

    if (sobj && newobj)
    {
      *newobj = sobj;
      return ((PyVTKSpecialObject*)sobj)->vtk_ptr;
    }
    else if (sobj)
    {
      char error_text[2048];
      Py_DECREF(sobj);
      auto result = vtk::format_to_n(error_text, sizeof(error_text),
        "cannot pass {:.500s} as a non-const {:.500s} reference", object_type, result_type);
      *result.out = '\0';
      PyErr_SetString(PyExc_TypeError, error_text);
      return nullptr;
    }

    // If a TypeError occurred, clear it and set our own error
    PyObject* ex = PyErr_Occurred();
    if (ex != nullptr)
    {
      if (PyErr_GivenExceptionMatches(ex, PyExc_TypeError))
      {
        PyErr_Clear();
      }
      else
      {
        return nullptr;
      }
    }
  }

#ifdef VTKPYTHONDEBUG
  vtkGenericWarningMacro("vtk bad argument, type conversion failed.");
#endif

  char error_string[2048];
  auto result = vtk::format_to_n(error_string, sizeof(error_string),
    "method requires a {:.500s}, a {:.500s} was provided.", result_type, object_type);
  *result.out = '\0';
  PyErr_SetString(PyExc_TypeError, error_string);

  return nullptr;
}

//------------------------------------------------------------------------------
void vtkPythonUtil::AddNamespaceToMap(PyObject* module)
{
  if (!PyVTKNamespace_Check(module))
  {
    return;
  }

  const char* name = PyVTKNamespace_GetName(module);
  // let's make sure it isn't already there
  vtkPythonNamespaceMap::iterator i = vtkPythonMap->NamespaceMap->find(name);
  if (i != vtkPythonMap->NamespaceMap->end())
  {
    return;
  }

  (*vtkPythonMap->NamespaceMap)[name] = module;
}

//------------------------------------------------------------------------------
// This method is called from PyVTKNamespace_Delete
void vtkPythonUtil::RemoveNamespaceFromMap(PyObject* obj)
{
  if (vtkPythonMap && PyVTKNamespace_Check(obj))
  {
    // Match on the object, not on its name: the garbage collector may already
    // have cleared the module dict, and then PyModule_GetName() returns null.
    vtkPythonNamespaceMap::iterator it = vtkPythonMap->NamespaceMap->begin();
    for (; it != vtkPythonMap->NamespaceMap->end(); ++it)
    {
      if (it->second == obj)
      {
        // The map has a pointer to the object, but does not hold a
        // reference, therefore there is no decref.
        vtkPythonMap->NamespaceMap->erase(it);
        break;
      }
    }
  }
}

//------------------------------------------------------------------------------
PyObject* vtkPythonUtil::FindNamespace(const char* name)
{
  if (vtkPythonMap)
  {
    vtkPythonNamespaceMap::iterator it = vtkPythonMap->NamespaceMap->find(name);
    if (it != vtkPythonMap->NamespaceMap->end())
    {
      return it->second;
    }
  }

  return nullptr;
}

//------------------------------------------------------------------------------
void vtkPythonUtil::AddEnumToMap(PyTypeObject* enumtype, const char* name)
{
  // Only add to map if it isn't already there
  vtkPythonEnumMap::iterator i = vtkPythonMap->EnumMap->find(name);
  if (i == vtkPythonMap->EnumMap->end())
  {
    (*vtkPythonMap->EnumMap)[name] = enumtype;
  }
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::FindEnum(const char* name)
{
  PyTypeObject* pytype = nullptr;

  if (vtkPythonMap)
  {
    vtkPythonEnumMap::iterator it = vtkPythonMap->EnumMap->find(name);
    if (it != vtkPythonMap->EnumMap->end())
    {
      pytype = it->second;
    }
  }

  return pytype;
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::FindBaseTypeObject(const char* name)
{
  PyVTKClass* info = vtkPythonUtil::FindClass(name);
  if (info)
  {
    // in case of override, drill down to get the original (non-override) type,
    // that's what we need to use for the base class of other wrapped classes
    for (PyTypeObject* pytype = info->py_type; pytype != nullptr;
         pytype =
#if PY_VERSION_HEX >= 0x030A0000
           (PyTypeObject*)PyType_GetSlot(pytype, Py_tp_base)
#else
           pytype->tp_base
#endif
    )
    {
      if (strcmp(vtkPythonUtil::StripModuleFromType(pytype), name) == 0)
      {
        return pytype;
      }
    }
    return info->py_type;
  }

  return nullptr;
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::FindClassTypeObject(const char* name)
{
  PyVTKClass* info = vtkPythonUtil::FindClass(name);
  if (info)
  {
    return info->py_type;
  }

  return nullptr;
}

//------------------------------------------------------------------------------
PyTypeObject* vtkPythonUtil::FindSpecialTypeObject(const char* name)
{
  PyVTKSpecialType* info = vtkPythonUtil::FindSpecialType(name);
  if (info)
  {
    return info->py_type;
  }

  return nullptr;
}

//------------------------------------------------------------------------------
bool vtkPythonUtil::ImportModule(const char* fullname, PyObject* globals)
{
  // strip all but the final part of the path
  const char* name = std::strrchr(fullname, '.');
  if (name == nullptr)
  {
    name = fullname;
  }
  else if (name[0] == '.')
  {
    name++;
  }

  // check whether the module is already loaded
  if (vtkPythonMap)
  {
    vtkPythonModuleList* ml = vtkPythonMap->ModuleList;
    if (std::find(ml->begin(), ml->end(), name) != ml->end())
    {
      return true;
    }
  }

  PyObject* m = nullptr;

  if (fullname == name || (fullname[0] == '.' && &fullname[1] == name))
  {
    // try relative import
    m = PyImport_ImportModuleLevel(name, globals, nullptr, nullptr, 1);
    if (!m)
    {
      PyErr_Clear();
    }
  }

  if (!m)
  {
    // try absolute import
    m = PyImport_ImportModule(fullname);
  }

  if (!m)
  {
    PyErr_Clear();
    return false;
  }

  Py_DECREF(m);
  return true;
}

//------------------------------------------------------------------------------
void vtkPythonUtil::AddModule(const char* name)
{
  auto* list = vtkPythonMap->ModuleList;

  // Register module name into pending list for deferred side module loading
  if (PyObject* module = PyImport_ImportModule("vtkmodules"))
  {
    PyObject* result = PyObject_CallMethod(module, "on_vtk_module_init", "s", name);
    Py_DECREF(module);
    if (result)
    {
      list->emplace_back(name);
      Py_DECREF(result);
    }
  }
}

//------------------------------------------------------------------------------
// mangle a void pointer into a SWIG-style string
std::string vtkPythonUtil::ManglePointer(const void* ptr, const char* type)
{
  int ndigits = 2 * (int)sizeof(void*);
  union vtkPythonUtilConstPointerUnion u;
  u.p = ptr;
  return vtk::format("_{:0{}x}_{}", static_cast<unsigned long long>(u.l), ndigits, type);
}

//------------------------------------------------------------------------------
// unmangle a void pointer from a SWIG-style string
void* vtkPythonUtil::UnmanglePointer(char* ptrText, int* len, const char* type)
{
  int i;
  union vtkPythonUtilPointerUnion u;
  char text[1024];

  // Do some minimal checks that it might be a swig pointer.
  if (*len < 256 && *len > 4 && ptrText[0] == '_')
  {
    strncpy(text, ptrText, *len);
    text[*len] = '\0';
    i = *len;
    // Allow one null byte, in case trailing null is part of *len
    if (i > 0 && text[i - 1] == '\0')
    {
      i--;
    }
    // Verify that there are no other null bytes
    while (i > 0 && text[i - 1] != '\0')
    {
      i--;
    }

    // If no null bytes, then do a full check for a swig pointer
    if (i == 0)
    {
      const std::string_view textView(text);
      std::string_view typeCheck;
      auto lAndTypeResult = vtk::scan<unsigned long long, std::string_view>(textView, "_{:x}_{:s}");
      if (lAndTypeResult)
      {
        std::tie(u.l, typeCheck) = lAndTypeResult->values();
        if (typeCheck == type)
        { // successfully unmangle
          *len = 0;
          return u.p;
        }
        // mangled pointer of wrong type
        *len = -1;
        return nullptr;
      }
      // mangled pointer of wrong type
      *len = -1;
      return nullptr;
    }
  }

  // couldn't unmangle: return string as void pointer if it didn't look
  // like a SWIG mangled pointer
  return (void*)ptrText;
}

//------------------------------------------------------------------------------
Py_hash_t vtkPythonUtil::VariantHash(const vtkVariant* v)
{
  Py_hash_t h = -1;

  // This uses the same rules as the vtkVariant "==" operator.
  // All types except for vtkObject are converted to strings.
  // Quite inefficient, but it gets the job done.  Fortunately,
  // the python vtkVariant is immutable, so its hash can be cached.

  switch (v->GetType())
  {
    case VTK_OBJECT:
    {
      h = PY_HASHPOINTER(v->ToVTKObject());
      break;
    }

    default:
    {
      std::string s = v->ToString();
      PyObject* tmp = PyUnicode_FromString(s.c_str());
      h = PyObject_Hash(tmp);
      Py_DECREF(tmp);
      break;
    }
  }

  return h;
}

//------------------------------------------------------------------------------
void vtkPythonVoidFunc(void* arg)
{
  PyObject *arglist, *result;
  PyObject* func = (PyObject*)arg;

  // Sometimes it is possible for the function to be invoked after
  // Py_Finalize is called, this will cause nasty errors so we return if
  // the interpreter is not initialized.
  if (Py_IsInitialized() == 0)
  {
    return;
  }

#ifdef VTK_PYTHON_HAS_GIL
  vtkPythonScopeGilEnsurer gilEnsurer(true);
#endif

  arglist = Py_BuildValue("()");

  result = PyObject_Call(func, arglist, nullptr);
  Py_DECREF(arglist);

  if (result)
  {
    Py_XDECREF(result);
  }
  else
  {
    if (PyErr_ExceptionMatches(PyExc_KeyboardInterrupt))
    {
      std::cerr << "Caught a Ctrl-C within python, exiting program.\n";
      Py_Exit(1);
    }
    PyErr_PrintEx(0); // not kept in sys.last_exc: it would keep the frames alive
  }
}

//------------------------------------------------------------------------------
void vtkPythonVoidFuncArgDelete(void* arg)
{
  PyObject* func = (PyObject*)arg;

  // Sometimes it is possible for the function to be invoked after
  // Py_Finalize is called, this will cause nasty errors so we return if
  // the interpreter is not initialized.
  if (Py_IsInitialized() == 0)
  {
    return;
  }

#ifdef VTK_PYTHON_HAS_GIL
  vtkPythonScopeGilEnsurer gilEnsurer(true);
#endif

  if (func)
  {
    Py_DECREF(func);
  }
}

//------------------------------------------------------------------------------
// Registry of VTK property getsets, keyed by (type, name).  This lets the
// get and set halves of a property that are defined on different classes in the
// hierarchy be combined without reaching into private CPython descriptor
// internals (PyGetSetDescrObject), which are not available under the Limited
// API.  The map is populated by AddGetSetToMap as each class is wrapped.
//
// Unlike the other static maps in this file (ObjectMap, GhostMap, ...), which
// rely on the GIL and are not safe for a free-threaded (no-GIL) build, access
// to this map is additionally guarded by its own mutex.  The values stored are
// plain PyGetSetDef* (pointers into static, permanently-allocated arrays
// generated at wrap time), so it's safe to copy one out and return it after
// releasing the lock.
static std::map<std::pair<PyTypeObject*, std::string>, PyGetSetDef*>* vtkPythonGetSetMap = nullptr;
static std::mutex& vtkPythonGetSetMapMutex()
{
  static std::mutex mutex;
  return mutex;
}

void vtkPythonUtil::AddGetSetToMap(PyTypeObject* pytype, PyGetSetDef* getset)
{
  std::scoped_lock<std::mutex> lock(vtkPythonGetSetMapMutex());
  if (vtkPythonGetSetMap == nullptr)
  {
    vtkPythonGetSetMap = new std::map<std::pair<PyTypeObject*, std::string>, PyGetSetDef*>();
  }
  std::pair<PyTypeObject*, std::string> key(pytype, getset->name);
  vtkPythonGetSetMap->emplace(key, getset);
}

PyGetSetDef* vtkPythonUtil::FindGetSetDescriptor(PyTypeObject* pytype, PyObject* key)
{
  const char* name = PyUnicode_AsUTF8AndSize(key, nullptr);
  if (name == nullptr)
  {
    PyErr_Clear();
    return nullptr;
  }
  std::string nameStr(name);

  std::scoped_lock<std::mutex> lock(vtkPythonGetSetMapMutex());
  if (vtkPythonGetSetMap == nullptr)
  {
    return nullptr;
  }
  // Walk the type hierarchy; a property half may be defined on a base class.
  PyTypeObject* tp = pytype;
  while (tp != nullptr)
  {
    std::pair<PyTypeObject*, std::string> tpKey(tp, nameStr);
    auto it = vtkPythonGetSetMap->find(tpKey);
    if (it != vtkPythonGetSetMap->end())
    {
      return it->second;
    }
    tp = (PyTypeObject*)PyType_GetSlot(tp, Py_tp_base);
  }
  return nullptr;
}
VTK_ABI_NAMESPACE_END
