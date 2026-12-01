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
 * Each virtual method below does vtkDataObject's part, then calls the Python
 * object's hook if its class defines one. The hooks have names of their own so
 * that a Python method never calls back into the C++ method that called it.
 *
 * - ShallowCopy(src) calls OnShallowCopy(src), DeepCopy(src) OnDeepCopy(src).
 *   Executives copy an output with NewInstance() and ShallowCopy(), so
 *   OnShallowCopy must bring the contents across.
 * - Initialize() calls OnInitialize(); executives initialize an output before
 *   every RequestData.
 * - GetActualMemorySize() adds OnGetActualMemorySize(), in kibibytes.
 * - PrintSelf(os, indent) writes the string OnPrintSelf(indent) returns.
 * - NewInstance() calls the Python class with no arguments.
 * - vtkExternalDataObject's Describe(summary), ComputeRange(name, association,
 *   component), GetConvertedDataObjectType() and ConvertTo(output) call
 *   OnDescribe, OnComputeRange, OnGetConvertedDataObjectType and OnConvertTo.
 *
 * GetClassName() is "vtkPythonDataObject" and GetDataObjectType() is
 * VTK_EXTERNAL_DATA_OBJECT for every Python class, and IsA() and SafeDownCast()
 * know only the C++ classes. The Python classes are data types of their own:
 * IsDataType(name), which executives check input and output types with, is
 * also true for the Python class and its Python bases, by name ("MyData",
 * unless a wrapped C++ class has that name) or by module and qualified name
 * ("mymodule.MyData"), and GetDataTypeName() gives the latter. A filter whose
 * output keeps its input's type then makes a new output when the input's
 * Python class changes. GetPythonClassName() gives the Python class's name,
 * which Print() and VTK's errors and warnings use.
 *
 * The C++ object holds no reference to its Python object: it finds it from its
 * own pointer. VTK's Python wrapper keeps a Python subclass's class and
 * attributes while the C++ object lives, so the contents travel with the object
 * through C++ code. A vtkPythonDataObject made in C++ behaves as a vtkDataObject.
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
   * vtkDataObject's, the Python class's name, then what the Python object's
   * OnPrintSelf(indent) returns.
   */
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * The name of this object's Python class: "vtkPythonDataObject" for one made
   * in C++.
   */
  const char* GetPythonClassName();

  /**
   * vtkObject's, with the Python class's name in place of the C++ class's:
   * what Print() starts with and VTK's errors and warnings name it by.
   */
  std::string GetObjectDescription() const override;

  /**
   * The Python class's module and qualified name ("mymodule.MyData"), or
   * "vtkPythonDataObject" for an object made in C++.
   */
  const char* GetDataTypeName() override;

  /**
   * IsA(name), or the name ("MyData") or module and qualified name
   * ("mymodule.MyData") of the Python class or of one of its bases that derive
   * from vtkPythonDataObject. A name that is also a wrapped C++ class's means
   * that class only.
   */
  bool IsDataType(const char* name) override;

  /**
   * The Python object's OnDescribe(summary), true if it returns a true value.
   */
  bool Describe(vtkDataObjectSummary* summary) override;

  /**
   * The Python object's OnComputeRange(name, association, component), which
   * returns (minimum, maximum) or None.
   */
  bool ComputeRange(const char* name, int association, int component, double range[2]) override;

  /**
   * The Python object's OnGetConvertedDataObjectType(), an int, or -1.
   */
  int GetConvertedDataObjectType() override;

  /**
   * The Python object's OnConvertTo(output), true if it returns a true value.
   */
  bool ConvertTo(vtkDataObject* output) override;

  /**
   * vtkDataObject's, then the Python object's OnInitialize().
   */
  void Initialize() override;

  /**
   * vtkDataObject's, then the Python object's OnShallowCopy(src).
   */
  void ShallowCopy(vtkDataObject* src) override;

  /**
   * vtkDataObject's, then the Python object's OnDeepCopy(src).
   */
  void DeepCopy(vtkDataObject* src) override;

  /**
   * vtkDataObject's, plus the Python object's OnGetActualMemorySize(), in
   * kibibytes.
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
   * A new object of this object's Python class, made by calling the class with
   * no arguments. If there is none, a vtkPythonDataObject. If the call fails,
   * an error is reported and the result is a vtkPythonDataObject too, as a
   * failed run's output holds nothing: a filter that requires the Python class
   * refuses it.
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
