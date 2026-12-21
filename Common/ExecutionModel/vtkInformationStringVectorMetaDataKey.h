// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkInformationStringVectorMetaDataKey
 * @brief   key used to define meta-data of type a vector of strings
 * vtkInformationStringVectorMetaDataKey is a vtkInformationStringVectorKey that (shallow) copies
 * itself downstream during the REQUEST_INFORMATION pass, as vtkInformationDataObjectMetaDataKey
 * does for a data object: a producer sets it on its output information in RequestInformation, and
 * every consumer downstream finds it on its input information, unless a filter on the way sets
 * another value on its output.
 *
 * @sa vtkInformationDataObjectMetaDataKey vtkInformationIntegerRequestKey
 */

#ifndef vtkInformationStringVectorMetaDataKey_h
#define vtkInformationStringVectorMetaDataKey_h

#include "vtkCommonExecutionModelModule.h" // For export macro
#include "vtkInformationStringVectorKey.h"

#include "vtkCommonInformationKeyManager.h" // Manage instances of this type.

VTK_ABI_NAMESPACE_BEGIN
class VTKCOMMONEXECUTIONMODEL_EXPORT vtkInformationStringVectorMetaDataKey
  : public vtkInformationStringVectorKey
{
public:
  vtkTypeMacro(vtkInformationStringVectorMetaDataKey, vtkInformationStringVectorKey);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  vtkInformationStringVectorMetaDataKey(const char* name, const char* location);
  ~vtkInformationStringVectorMetaDataKey() override;

  /**
   * This method simply returns a new vtkInformationStringVectorMetaDataKey, given a name and a
   * location. This method is provided for wrappers. Use the constructor directly from C++ instead.
   */
  static VTK_NEWINSTANCE vtkInformationStringVectorMetaDataKey* MakeKey(
    const char* name, const char* location)
  {
    return new vtkInformationStringVectorMetaDataKey(name, location);
  }

  /**
   * Copies the key from fromInfo to toInfo if request has the REQUEST_INFORMATION()
   * key. This is used by the pipeline to propagate this key downstream.
   */
  void CopyDefaultInformation(
    vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo) override;

private:
  vtkInformationStringVectorMetaDataKey(const vtkInformationStringVectorMetaDataKey&) = delete;
  void operator=(const vtkInformationStringVectorMetaDataKey&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
