// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkInformationStringVectorMetaDataKey.h"

#include "vtkInformation.h"
#include "vtkStreamingDemandDrivenPipeline.h"

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkInformationStringVectorMetaDataKey::vtkInformationStringVectorMetaDataKey(
  const char* name, const char* location)
  : vtkInformationStringVectorKey(name, location)
{
}

//------------------------------------------------------------------------------
vtkInformationStringVectorMetaDataKey::~vtkInformationStringVectorMetaDataKey() = default;

//------------------------------------------------------------------------------
void vtkInformationStringVectorMetaDataKey::CopyDefaultInformation(
  vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo)
{
  if (request->Has(vtkStreamingDemandDrivenPipeline::REQUEST_INFORMATION()))
  {
    this->ShallowCopy(fromInfo, toInfo);
  }
}

//------------------------------------------------------------------------------
void vtkInformationStringVectorMetaDataKey::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
