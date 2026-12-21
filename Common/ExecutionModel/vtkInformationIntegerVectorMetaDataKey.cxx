// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkInformationIntegerVectorMetaDataKey.h"

#include "vtkInformation.h"
#include "vtkStreamingDemandDrivenPipeline.h"

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkInformationIntegerVectorMetaDataKey::vtkInformationIntegerVectorMetaDataKey(
  const char* name, const char* location)
  : vtkInformationIntegerVectorKey(name, location)
{
}

//------------------------------------------------------------------------------
vtkInformationIntegerVectorMetaDataKey::~vtkInformationIntegerVectorMetaDataKey() = default;

//------------------------------------------------------------------------------
void vtkInformationIntegerVectorMetaDataKey::CopyDefaultInformation(
  vtkInformation* request, vtkInformation* fromInfo, vtkInformation* toInfo)
{
  if (request->Has(vtkStreamingDemandDrivenPipeline::REQUEST_INFORMATION()))
  {
    this->ShallowCopy(fromInfo, toInfo);
  }
}

//------------------------------------------------------------------------------
void vtkInformationIntegerVectorMetaDataKey::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
