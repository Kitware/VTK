// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkInformationIntegerVectorMetaDataKey
 * @brief   key used to define meta-data of type a vector of integers
 * vtkInformationIntegerVectorMetaDataKey is a vtkInformationIntegerVectorKey that (shallow) copies
 * itself downstream during the REQUEST_INFORMATION pass, as vtkInformationDataObjectMetaDataKey
 * does for a data object: a producer sets it on its output information in RequestInformation, and
 * every consumer downstream finds it on its input information, unless a filter on the way sets
 * another value on its output.
 *
 * @sa vtkInformationDataObjectMetaDataKey vtkInformationIntegerRequestKey
 */

#ifndef vtkInformationIntegerVectorMetaDataKey_h
#define vtkInformationIntegerVectorMetaDataKey_h

#include "vtkCommonExecutionModelModule.h" // For export macro
#include "vtkInformationIntegerVectorKey.h"

#include "vtkCommonInformationKeyManager.h" // Manage instances of this type.

VTK_ABI_NAMESPACE_BEGIN
class VTKCOMMONEXECUTIONMODEL_EXPORT vtkInformationIntegerVectorMetaDataKey
  : public vtkInformationIntegerVectorKey
{
public:
  vtkTypeMacro(vtkInformationIntegerVectorMetaDataKey, vtkInformationIntegerVectorKey);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  vtkInformationIntegerVectorMetaDataKey(const char* name, const char* location);
  ~vtkInformationIntegerVectorMetaDataKey() override;

  /**
   * This method simply returns a new vtkInformationIntegerVectorMetaDataKey, given a name and a
   * location. This method is provided for wrappers. Use the constructor directly from C++ instead.
   */
  static VTK_NEWINSTANCE vtkInformationIntegerVectorMetaDataKey* MakeKey(
    const char* name, const char* location)
  {
    return new vtkInformationIntegerVectorMetaDataKey(name, location);
  }

  /**
   * Copies the key from fromInfo to toInfo if request has the REQUEST_INFORMATION()
   * key. This is used by the pipeline to propagate this key downstream.
   */
  void CopyDefaultInformation(
    vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo) override;

private:
  vtkInformationIntegerVectorMetaDataKey(const vtkInformationIntegerVectorMetaDataKey&) = delete;
  void operator=(const vtkInformationIntegerVectorMetaDataKey&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
