// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkInformationDoubleVectorMetaDataKey.h"

#include "vtkInformation.h"
#include "vtkStreamingDemandDrivenPipeline.h"

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkInformationDoubleVectorMetaDataKey::vtkInformationDoubleVectorMetaDataKey(
  const char* name, const char* location)
  : vtkInformationDoubleVectorKey(name, location)
{
}

//------------------------------------------------------------------------------
vtkInformationDoubleVectorMetaDataKey::~vtkInformationDoubleVectorMetaDataKey() = default;

//------------------------------------------------------------------------------
void vtkInformationDoubleVectorMetaDataKey::CopyDefaultInformation(
  vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo)
{
  if (request->Has(vtkStreamingDemandDrivenPipeline::REQUEST_INFORMATION()))
  {
    this->ShallowCopy(fromInfo, toInfo);
  }
}

//------------------------------------------------------------------------------
void vtkInformationDoubleVectorMetaDataKey::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
