// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkExternalDataObject
 * @brief   a data object whose contents a library outside VTK owns and understands
 *
 * vtkExternalDataObject carries data through VTK pipelines that VTK does not
 * look into: data of a model VTK's data objects cannot hold without copying or
 * losing something, processed by algorithms and drawn by mappers that the same
 * library provides. VTK sees only what its own machinery needs:
 *
 * - the data object's life: a new instance, a shallow copy that shares the
 *   contents, Initialize(), the modification time, the information (time step,
 *   piece), the memory size, as for any data object;
 * - Describe(): a vtkDataObjectSummary of the data (kind, bounds, counts,
 *   arrays), which array menus, color maps and camera resets need, and
 *   ComputeRange() for an array's range when one is asked for;
 * - ConvertTo(): the data as a VTK data object, of the type
 *   GetConvertedDataObjectType() names, for VTK's own algorithms, views and
 *   writers. vtkExternalDataToDataObject is the filter that calls it.
 *
 * Nothing else: no arrays, points or cells. Drawing is a mapper's, which the
 * library provides too.
 *
 * The class is abstract: a library subclasses it. Every subclass has the type
 * id VTK_EXTERNAL_DATA_OBJECT; algorithms tell the subclasses apart by
 * IsDataType(), which a subclass whose types are not C++ classes overrides
 * (with GetDataTypeName()). Such a subclass also keeps its type through
 * NewInstance(), ShallowCopy() and DeepCopy() (see vtkDataObject::IsDataType()).
 *
 * @sa
 * vtkDataObjectSummary vtkExternalDataToDataObject
 */

#ifndef vtkExternalDataObject_h
#define vtkExternalDataObject_h

#include "vtkCommonDataModelModule.h" // For export macro
#include "vtkDataObject.h"

VTK_ABI_NAMESPACE_BEGIN
class vtkDataObjectSummary;

class VTKCOMMONDATAMODEL_EXPORT vtkExternalDataObject : public vtkDataObject
{
public:
  vtkAbstractTypeMacro(vtkExternalDataObject, vtkDataObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Returns VTK_EXTERNAL_DATA_OBJECT.
   */
  int GetDataObjectType() VTK_FUTURE_CONST override { return VTK_EXTERNAL_DATA_OBJECT; }

  /**
   * Describe the data in `summary`, which the caller has initialized. False if
   * there is nothing to describe (the default).
   */
  virtual bool Describe(vtkDataObjectSummary* summary);

  /**
   * The range of the array `name` of `association`, of a component or (component
   * -1) of the magnitude. False if there is no such array or no range (the
   * default).
   */
  virtual bool ComputeRange(const char* name, int association, int component, double range[2]);

  /**
   * The type id of the VTK data object ConvertTo() gives, or -1 if the data has
   * no conversion (the default). Known before the data is, from the subclass.
   */
  virtual int GetConvertedDataObjectType();

  /**
   * The data as a VTK data object, into `output`, of the type
   * GetConvertedDataObjectType() names. False if it failed (the default).
   */
  virtual bool ConvertTo(vtkDataObject* output);

  ///@{
  /**
   * Retrieve an instance of this class from an information object.
   */
  static vtkExternalDataObject* GetData(vtkInformation* info);
  static vtkExternalDataObject* GetData(vtkInformationVector* v, int i = 0);
  ///@}

protected:
  vtkExternalDataObject();
  ~vtkExternalDataObject() override;

private:
  vtkExternalDataObject(const vtkExternalDataObject&) = delete;
  void operator=(const vtkExternalDataObject&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
