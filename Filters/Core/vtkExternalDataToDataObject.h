// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkExternalDataToDataObject
 * @brief   an external data object as a VTK data object
 *
 * The output is what the input's ConvertTo() gives, of the type its
 * GetConvertedDataObjectType() names: the one way from a vtkExternalDataObject
 * to VTK's own algorithms, views and writers.
 *
 * @sa
 * vtkExternalDataObject
 */

#ifndef vtkExternalDataToDataObject_h
#define vtkExternalDataToDataObject_h

#include "vtkAlgorithm.h"
#include "vtkFiltersCoreModule.h" // For export macro

VTK_ABI_NAMESPACE_BEGIN
class VTKFILTERSCORE_EXPORT vtkExternalDataToDataObject : public vtkAlgorithm
{
public:
  static vtkExternalDataToDataObject* New();
  vtkTypeMacro(vtkExternalDataToDataObject, vtkAlgorithm);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  vtkTypeBool ProcessRequest(
    vtkInformation* request, vtkInformationVector** inInfo, vtkInformationVector* outInfo) override;

protected:
  vtkExternalDataToDataObject();
  ~vtkExternalDataToDataObject() override;

  int FillInputPortInformation(int port, vtkInformation* info) override;
  int FillOutputPortInformation(int port, vtkInformation* info) override;

private:
  vtkExternalDataToDataObject(const vtkExternalDataToDataObject&) = delete;
  void operator=(const vtkExternalDataToDataObject&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
