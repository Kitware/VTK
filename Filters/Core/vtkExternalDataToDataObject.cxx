// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkExternalDataToDataObject.h"

#include "vtkDataObjectTypes.h"
#include "vtkDemandDrivenPipeline.h"
#include "vtkExternalDataObject.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkObjectFactory.h"
#include "vtkSmartPointer.h"

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkExternalDataToDataObject);

//------------------------------------------------------------------------------
vtkExternalDataToDataObject::vtkExternalDataToDataObject()
{
  this->SetNumberOfInputPorts(1);
  this->SetNumberOfOutputPorts(1);
}

//------------------------------------------------------------------------------
vtkExternalDataToDataObject::~vtkExternalDataToDataObject() = default;

//------------------------------------------------------------------------------
int vtkExternalDataToDataObject::FillInputPortInformation(int, vtkInformation* info)
{
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkExternalDataObject");
  return 1;
}

//------------------------------------------------------------------------------
int vtkExternalDataToDataObject::FillOutputPortInformation(int, vtkInformation* info)
{
  info->Set(vtkDataObject::DATA_TYPE_NAME(), "vtkDataObject");
  return 1;
}

//------------------------------------------------------------------------------
vtkTypeBool vtkExternalDataToDataObject::ProcessRequest(
  vtkInformation* request, vtkInformationVector** inInfo, vtkInformationVector* outInfo)
{
  if (request->Has(vtkDemandDrivenPipeline::REQUEST_DATA_OBJECT()))
  {
    vtkExternalDataObject* input = vtkExternalDataObject::GetData(inInfo[0]);
    vtkInformation* info = outInfo->GetInformationObject(0);
    const int type = input ? input->GetConvertedDataObjectType() : -1;
    if (type < 0)
    {
      vtkErrorMacro("The input has no conversion to a VTK data object.");
      return 0;
    }
    vtkDataObject* output = info->Get(vtkDataObject::DATA_OBJECT());
    if (!output || output->GetDataObjectType() != type)
    {
      vtkSmartPointer<vtkDataObject> made =
        vtkSmartPointer<vtkDataObject>::Take(vtkDataObjectTypes::NewDataObject(type));
      if (!made)
      {
        vtkErrorMacro("Cannot make a data object of type " << type << ".");
        return 0;
      }
      info->Set(vtkDataObject::DATA_OBJECT(), made);
    }
    return 1;
  }
  if (request->Has(vtkDemandDrivenPipeline::REQUEST_DATA()))
  {
    vtkExternalDataObject* input = vtkExternalDataObject::GetData(inInfo[0]);
    vtkDataObject* output = vtkDataObject::GetData(outInfo);
    if (!input || !output)
    {
      return 0;
    }
    if (!input->ConvertTo(output))
    {
      vtkErrorMacro("Converting the input failed.");
      return 0;
    }
    return 1;
  }
  return this->Superclass::ProcessRequest(request, inInfo, outInfo);
}

//------------------------------------------------------------------------------
void vtkExternalDataToDataObject::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
