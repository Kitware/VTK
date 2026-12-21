// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkInformationStringVectorRequestKey
 * @brief   key that can be used to request a vector of strings from the pipeline
 * vtkInformationStringVectorRequestKey is a vtkInformationStringVectorKey that can be used to
 * request a vector of strings from upstream, as vtkInformationIntegerRequestKey
 * requests an integer: the names of the arrays a consumer needs, say, so that a
 * reader reads those alone. First, the key copies itself upstream during
 * REQUEST_UPDATE_EXTENT, so that algorithms that do not know it pass it on (one
 * that needs more adds to it on its input information in RequestUpdateExtent).
 * Second, after a successful execution, it stores its value in the data object's
 * information, under DataKey (the key itself, unless a subclass sets another).
 * Third, before execution, it asks the pipeline to execute if the requested value
 * differs from the value stored: the same strings in the same order (a producer
 * that reads a request as a set may want it sorted).
 *
 * A request of no strings cannot be told from no request: remove the key instead.
 *
 * @sa vtkInformationIntegerRequestKey vtkInformationStringVectorMetaDataKey
 */

#ifndef vtkInformationStringVectorRequestKey_h
#define vtkInformationStringVectorRequestKey_h

#include "vtkCommonExecutionModelModule.h" // For export macro
#include "vtkInformationStringVectorKey.h"

#include "vtkCommonInformationKeyManager.h" // Manage instances of this type.

VTK_ABI_NAMESPACE_BEGIN
class VTKCOMMONEXECUTIONMODEL_EXPORT vtkInformationStringVectorRequestKey
  : public vtkInformationStringVectorKey
{
public:
  vtkTypeMacro(vtkInformationStringVectorRequestKey, vtkInformationStringVectorKey);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  vtkInformationStringVectorRequestKey(const char* name, const char* location);
  ~vtkInformationStringVectorRequestKey() override;

  /**
   * This method simply returns a new vtkInformationStringVectorRequestKey, given a name and a
   * location. This method is provided for wrappers. Use the constructor directly from C++ instead.
   */
  static VTK_NEWINSTANCE vtkInformationStringVectorRequestKey* MakeKey(
    const char* name, const char* location)
  {
    return new vtkInformationStringVectorRequestKey(name, location);
  }

  /**
   * Returns true if dobjInfo has no value of DataKey, or one that differs from the
   * value stored in pipelineInfo using this key.
   */
  bool NeedToExecute(vtkInformation* pipelineInfo, vtkInformation* dobjInfo) override;

  /**
   * Copies the value stored in pipelineInfo using this key into dobjInfo, under
   * DataKey.
   */
  void StoreMetaData(
    vtkInformation* request, vtkInformation* pipelineInfo, vtkInformation* dobjInfo) override;

  /**
   * Copies the value stored in fromInfo using this key into toInfo if request has
   * the REQUEST_UPDATE_EXTENT key.
   */
  void CopyDefaultInformation(
    vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo) override;

protected:
  vtkInformationStringVectorKey* DataKey;

private:
  vtkInformationStringVectorRequestKey(const vtkInformationStringVectorRequestKey&) = delete;
  void operator=(const vtkInformationStringVectorRequestKey&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
