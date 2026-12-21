// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkInformationDoubleVectorMetaDataKey
 * @brief   key used to define meta-data of type a vector of doubles
 * vtkInformationDoubleVectorMetaDataKey is a vtkInformationDoubleVectorKey that (shallow) copies
 * itself downstream during the REQUEST_INFORMATION pass, as vtkInformationDataObjectMetaDataKey
 * does for a data object: a producer sets it on its output information in RequestInformation, and
 * every consumer downstream finds it on its input information, unless a filter on the way sets
 * another value on its output.
 *
 * @sa vtkInformationDataObjectMetaDataKey vtkInformationIntegerRequestKey
 */

#ifndef vtkInformationDoubleVectorMetaDataKey_h
#define vtkInformationDoubleVectorMetaDataKey_h

#include "vtkCommonExecutionModelModule.h" // For export macro
#include "vtkInformationDoubleVectorKey.h"

#include "vtkCommonInformationKeyManager.h" // Manage instances of this type.

VTK_ABI_NAMESPACE_BEGIN
class VTKCOMMONEXECUTIONMODEL_EXPORT vtkInformationDoubleVectorMetaDataKey
  : public vtkInformationDoubleVectorKey
{
public:
  vtkTypeMacro(vtkInformationDoubleVectorMetaDataKey, vtkInformationDoubleVectorKey);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  vtkInformationDoubleVectorMetaDataKey(const char* name, const char* location);
  ~vtkInformationDoubleVectorMetaDataKey() override;

  /**
   * This method simply returns a new vtkInformationDoubleVectorMetaDataKey, given a name and a
   * location. This method is provided for wrappers. Use the constructor directly from C++ instead.
   */
  static VTK_NEWINSTANCE vtkInformationDoubleVectorMetaDataKey* MakeKey(
    const char* name, const char* location)
  {
    return new vtkInformationDoubleVectorMetaDataKey(name, location);
  }

  /**
   * Copies the key from fromInfo to toInfo if request has the REQUEST_INFORMATION()
   * key. This is used by the pipeline to propagate this key downstream.
   */
  void CopyDefaultInformation(
    vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo) override;

private:
  vtkInformationDoubleVectorMetaDataKey(const vtkInformationDoubleVectorMetaDataKey&) = delete;
  void operator=(const vtkInformationDoubleVectorMetaDataKey&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
