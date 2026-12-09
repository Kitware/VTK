// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkPythonDataObject
 * @brief   a data object whose type and contents are defined in Python
 *
 * vtkPythonDataObject lets Python code define new data types that flow through
 * VTK pipelines, as vtkPythonAlgorithm lets it define algorithms. Subclass it in
 * Python and keep the contents in the instance's attributes.
 *
 * @code{.py}
 * class MyData(vtkPythonDataObject):
 *     def __init__(self, payload=None):
 *         self.payload = payload
 *     def OnShallowCopy(self, source):
 *         self.payload = getattr(source, "payload", None)
 *     def OnDeepCopy(self, source):
 *         self.payload = copy.deepcopy(getattr(source, "payload", None))
 *     def OnInitialize(self):
 *         self.payload = None
 * @endcode
 *
 * Each virtual method below first calls the superclass implementation, then
 * calls a hook method of the Python object if its class defines one. The hooks
 * have their own names so that a Python method never calls back into the C++
 * method that called it.
 *
 * - ShallowCopy(src) calls OnShallowCopy(src), and DeepCopy(src) calls
 *   OnDeepCopy(src). Executives copy an output with NewInstance() and
 *   ShallowCopy(), so OnShallowCopy must copy the contents.
 * - Initialize() calls OnInitialize(). Executives initialize an output before
 *   every RequestData.
 * - GetActualMemorySize() adds the value returned by OnGetActualMemorySize(),
 *   in kibibytes.
 * - PrintSelf(os, indent) prints the string returned by OnPrintSelf(indent).
 * - NewInstance() calls the Python class with no arguments.
 * - The vtkExternalDataObject methods Describe(summary), ComputeRange(name,
 *   association, component), GetConvertedDataObjectType() and ConvertTo(output)
 *   call OnDescribe, OnComputeRange, OnGetConvertedDataObjectType and
 *   OnConvertTo.
 *
 * For every Python class, GetClassName() returns "vtkPythonDataObject" and
 * GetDataObjectType() returns VTK_EXTERNAL_DATA_OBJECT, and IsA() and
 * SafeDownCast() only know the C++ classes. Each Python class is still a data
 * type of its own: IsDataType(name), which executives use to check input and
 * output types, also returns true for the Python class and its Python bases,
 * given either their name ("MyData", unless a wrapped C++ class has that name)
 * or their module and qualified name ("mymodule.MyData"). GetDataTypeName()
 * returns the latter. As a result, a filter whose output keeps the type of its
 * input creates a new output when the Python class of the input changes.
 * GetPythonClassName() returns the name of the Python class, which Print() and
 * VTK's error and warning messages use.
 *
 * The C++ object holds no reference to its Python object; it finds the Python
 * object from its own pointer. VTK's Python wrapper keeps the class and
 * attributes of a Python subclass alive as long as the C++ object exists, so
 * the contents travel with the object through C++ code. A vtkPythonDataObject
 * created in C++ behaves as a vtkDataObject.
 *
 * @sa
 * vtkPythonAlgorithm
 */

#ifndef vtkPythonDataObject_h
#define vtkPythonDataObject_h
#if !defined(__VTK_WRAP__) || defined(__VTK_WRAP_HIERARCHY__) || defined(__VTK_WRAP_PYTHON__)

#include "vtkExternalDataObject.h"
#include "vtkFiltersPythonModule.h" // For export macro

#include <string> // For the cached class names
#include <vector> // For the cached class names

VTK_ABI_NAMESPACE_BEGIN
class VTKFILTERSPYTHON_EXPORT vtkPythonDataObject : public vtkExternalDataObject
{
public:
  // vtkTypeMacro without NewInstanceInternal(), which this class forwards to Python.
  vtkAbstractTypeMacro(vtkPythonDataObject, vtkExternalDataObject);

  static vtkPythonDataObject* New();

  /**
   * Prints in the following sequence: Superclass, Python class name, and
   * the return value of the Python object's OnPrintSelf(indent).
   */
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Get the name of the Python class of this object. Returns
   * "vtkPythonDataObject" for an object created in C++.
   */
  const char* GetPythonClassName();

  /**
   * Returns the description from vtkObject, with the name of the Python class in
   * place of the name of the C++ class. Print() starts with it, and VTK's error
   * and warning messages use it to name the object.
   */
  std::string GetObjectDescription() const override;

  /**
   * Returns the module and qualified name of the Python class (for example
   * "mymodule.MyData"), or "vtkPythonDataObject" for an object created in C++.
   */
  const char* GetDataTypeName() override;

  /**
   * Returns true if IsA(name) is true, or if `name` is the name (for example
   * "MyData") or the module and qualified name (for example "mymodule.MyData")
   * of the Python class or of one of its bases that derive from
   * vtkPythonDataObject. A name that is also the name of a wrapped C++ class
   * refers to that C++ class only.
   */
  bool IsDataType(const char* name) override;

  /**
   * Calls the Python object's OnDescribe(summary). Returns true if it returns a
   * true value, and false if it returns a false value or is not defined.
   */
  bool Describe(vtkDataObjectSummary* summary) override;

  /**
   * Calls the Python object's OnComputeRange(name, association, component),
   * which returns (minimum, maximum), or None when there is no range. Returns
   * false if it returns None or is not defined.
   */
  bool ComputeRange(const char* name, int association, int component, double range[2]) override;

  /**
   * Returns the integer returned by the Python object's
   * OnGetConvertedDataObjectType(), or -1 if it is not defined.
   */
  int GetConvertedDataObjectType() override;

  /**
   * Calls the Python object's OnConvertTo(output). Returns true if it returns a
   * true value, and false if it returns a false value or is not defined.
   */
  bool ConvertTo(vtkDataObject* output) override;

  /**
   * Calls the superclass implementation, then the Python object's
   * OnInitialize().
   */
  void Initialize() override;

  /**
   * Calls the superclass implementation, then the Python object's
   * OnShallowCopy(src).
   */
  void ShallowCopy(vtkDataObject* src) override;

  /**
   * Calls the superclass implementation, then the Python object's
   * OnDeepCopy(src).
   */
  void DeepCopy(vtkDataObject* src) override;

  /**
   * Returns the memory size computed by the superclass plus the value returned
   * by the Python object's OnGetActualMemorySize(), in kibibytes.
   */
  unsigned long GetActualMemorySize() override;

  ///@{
  /**
   * Retrieve an instance of this class from an information object.
   */
  static vtkPythonDataObject* GetData(vtkInformation* info);
  static vtkPythonDataObject* GetData(vtkInformationVector* v, int i = 0);
  ///@}

protected:
  vtkPythonDataObject();
  ~vtkPythonDataObject() override;

  /**
   * Creates a new object of the Python class of this object by calling the class
   * with no arguments. Returns a vtkPythonDataObject for an object created in
   * C++. If the call fails, reports an error and also returns a
   * vtkPythonDataObject, which a filter that requires the Python class then
   * rejects.
   */
  vtkObjectBase* NewInstanceInternal() const override;

private:
  vtkPythonDataObject(const vtkPythonDataObject&) = delete;
  void operator=(const vtkPythonDataObject&) = delete;

  // Read the Python class's names and those of its bases, once.
  void FindPythonClass();

  bool PythonClassFound = false;
  std::string PythonClassName;
  std::string PythonTypeName;
  std::vector<std::string> PythonTypeNames;
};

VTK_ABI_NAMESPACE_END
#endif
#endif
