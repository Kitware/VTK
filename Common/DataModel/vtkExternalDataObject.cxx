// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkExternalDataObject.h"

#include "vtkInformation.h"
#include "vtkInformationVector.h"

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkExternalDataObject::vtkExternalDataObject() = default;

//------------------------------------------------------------------------------
vtkExternalDataObject::~vtkExternalDataObject() = default;

//------------------------------------------------------------------------------
bool vtkExternalDataObject::Describe(vtkDataObjectSummary*)
{
  return false;
}

//------------------------------------------------------------------------------
bool vtkExternalDataObject::ComputeRange(const char*, int, int, double[2])
{
  return false;
}

//------------------------------------------------------------------------------
int vtkExternalDataObject::GetConvertedDataObjectType()
{
  return -1;
}

//------------------------------------------------------------------------------
bool vtkExternalDataObject::ConvertTo(vtkDataObject*)
{
  return false;
}

//------------------------------------------------------------------------------
vtkExternalDataObject* vtkExternalDataObject::GetData(vtkInformation* info)
{
  return info ? vtkExternalDataObject::SafeDownCast(info->Get(DATA_OBJECT())) : nullptr;
}

//------------------------------------------------------------------------------
vtkExternalDataObject* vtkExternalDataObject::GetData(vtkInformationVector* v, int i)
{
  return vtkExternalDataObject::GetData(v->GetInformationObject(i));
}

//------------------------------------------------------------------------------
void vtkExternalDataObject::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
