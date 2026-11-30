// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkInformationStringVectorRequestKey.h"

#include "vtkInformation.h"
#include "vtkStreamingDemandDrivenPipeline.h"

#include <cstring>

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkInformationStringVectorRequestKey::vtkInformationStringVectorRequestKey(
  const char* name, const char* location)
  : vtkInformationStringVectorKey(name, location)
{
  this->DataKey = this;
}

//------------------------------------------------------------------------------
vtkInformationStringVectorRequestKey::~vtkInformationStringVectorRequestKey() = default;

//------------------------------------------------------------------------------
void vtkInformationStringVectorRequestKey::CopyDefaultInformation(
  vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo)
{
  if (request->Has(vtkStreamingDemandDrivenPipeline::REQUEST_UPDATE_EXTENT()))
  {
    this->ShallowCopy(fromInfo, toInfo);
  }
}

//------------------------------------------------------------------------------
bool vtkInformationStringVectorRequestKey::NeedToExecute(
  vtkInformation* pipelineInfo, vtkInformation* dobjInfo)
{
  if (!this->DataKey->Has(dobjInfo))
  {
    return true;
  }
  const int length = this->Length(pipelineInfo);
  if (this->DataKey->Length(dobjInfo) != length)
  {
    return true;
  }
  for (int i = 0; i < length; ++i)
  {
    const char* requested = this->Get(pipelineInfo, i);
    const char* stored = this->DataKey->Get(dobjInfo, i);
    if (!requested || !stored || std::strcmp(requested, stored) != 0)
    {
      return true;
    }
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkInformationStringVectorRequestKey::StoreMetaData(
  vtkInformation*, vtkInformation* pipelineInfo, vtkInformation* dobjInfo)
{
  dobjInfo->Remove(this->DataKey);
  const int length = this->Length(pipelineInfo);
  for (int i = 0; i < length; ++i)
  {
    this->DataKey->Append(dobjInfo, this->Get(pipelineInfo, i));
  }
}

//------------------------------------------------------------------------------
void vtkInformationStringVectorRequestKey::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
