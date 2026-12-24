// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkPointLabelRepresentation.h"

#include "vtkActor2D.h"
#include "vtkDataArray.h"
#include "vtkDataSet.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkLabeledDataMapper.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkRenderer.h"
#include "vtkScivisView.h"
#include "vtkSmartPointer.h"
#include "vtkTextProperty.h"

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkPointLabelRepresentation);

//------------------------------------------------------------------------------
vtkPointLabelRepresentation::vtkPointLabelRepresentation()
{
  vtkTextProperty* text = this->GetTextProperty();
  text->SetFontSize(14);
  text->SetJustificationToCentered();
  text->SetVerticalJustificationToCentered();
  this->Actor->SetMapper(this->Mapper);
  this->ApplyLabelMode();
}

//------------------------------------------------------------------------------
vtkPointLabelRepresentation::~vtkPointLabelRepresentation() = default;

//------------------------------------------------------------------------------
int vtkPointLabelRepresentation::FillInputPortInformation(int, vtkInformation* info)
{
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkDataSet");
  return 1;
}

//------------------------------------------------------------------------------
int vtkPointLabelRepresentation::RequestData(
  vtkInformation*, vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  vtkDataSet* input = vtkDataSet::GetData(inputVector[0], 0);
  vtkDataObject* output = vtkDataObject::GetData(outputVector, 0);
  if (output && input)
  {
    output->ShallowCopy(input);
  }
  // The mapper keeps a copy of its own: the input changes as the pipeline runs
  // again, while the labels are drawn from what was last shown.
  if (input)
  {
    vtkSmartPointer<vtkDataSet> shown = vtkSmartPointer<vtkDataSet>::Take(input->NewInstance());
    shown->ShallowCopy(input);
    this->Mapper->SetInputData(shown);
    this->ApplyLabelFormat(shown);
  }
  else
  {
    this->Mapper->RemoveAllInputs();
  }
  return 1;
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::ApplyLabelMode()
{
  if (this->LabelArrayName.empty())
  {
    this->Mapper->SetLabelModeToLabelIds();
    this->Mapper->SetFieldDataName(nullptr);
  }
  else
  {
    this->Mapper->SetLabelModeToLabelFieldData();
    this->Mapper->SetFieldDataName(this->LabelArrayName.c_str());
  }
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::ApplyLabelFormat(vtkDataSet* input)
{
  std::string format = this->LabelFormat;
  if (format.empty() && !this->LabelArrayName.empty())
  {
    // The mapper's own defaults are %f, and a character for a char array.
    if (vtkDataArray* array = input->GetPointData()->GetArray(this->LabelArrayName.c_str()))
    {
      const int type = array->GetDataType();
      if (type == VTK_FLOAT || type == VTK_DOUBLE)
      {
        format = "%g";
      }
      else if (type == VTK_CHAR || type == VTK_SIGNED_CHAR || type == VTK_UNSIGNED_CHAR)
      {
        format = "%d";
      }
    }
  }
  this->Mapper->SetLabelFormat(format.empty() ? nullptr : format.c_str());
}

//------------------------------------------------------------------------------
bool vtkPointLabelRepresentation::AddToView(vtkScivisView* view)
{
  // In the scene's renderer, whose camera places the points; drawn as an overlay.
  view->GetRenderer()->AddViewProp(this->Actor);
  return true;
}

//------------------------------------------------------------------------------
bool vtkPointLabelRepresentation::RemoveFromView(vtkScivisView* view)
{
  view->GetRenderer()->RemoveViewProp(this->Actor);
  return true;
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetVisibility(bool val)
{
  if (this->GetVisibility() == val)
  {
    return;
  }
  this->Actor->SetVisibility(val);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkPointLabelRepresentation::GetVisibility()
{
  return this->Actor->GetVisibility() != 0;
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetLabelArrayName(const char* name)
{
  const std::string value = name ? name : "";
  if (value == this->LabelArrayName)
  {
    return;
  }
  this->LabelArrayName = value;
  this->ApplyLabelMode();
  this->Modified();
}

//------------------------------------------------------------------------------
const char* vtkPointLabelRepresentation::GetLabelArrayName()
{
  return this->LabelArrayName.c_str();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetLabelFormat(const char* format)
{
  const std::string value = format ? format : "";
  if (value == this->LabelFormat)
  {
    return;
  }
  this->LabelFormat = value;
  this->ApplyLabelMode();
  this->Modified();
}

//------------------------------------------------------------------------------
const char* vtkPointLabelRepresentation::GetLabelFormat()
{
  return this->LabelFormat.c_str();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetLabeledComponent(int component)
{
  if (this->Mapper->GetLabeledComponent() == component)
  {
    return;
  }
  this->Mapper->SetLabeledComponent(component);
  this->Modified();
}

//------------------------------------------------------------------------------
int vtkPointLabelRepresentation::GetLabeledComponent()
{
  return this->Mapper->GetLabeledComponent();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetFontSize(int size)
{
  if (this->GetFontSize() == size)
  {
    return;
  }
  this->GetTextProperty()->SetFontSize(size);
  this->Modified();
}

//------------------------------------------------------------------------------
int vtkPointLabelRepresentation::GetFontSize()
{
  return this->GetTextProperty()->GetFontSize();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetColor(double r, double g, double b)
{
  double* current = this->GetColor();
  if (current[0] == r && current[1] == g && current[2] == b)
  {
    return;
  }
  this->GetTextProperty()->SetColor(r, g, b);
  this->Modified();
}

//------------------------------------------------------------------------------
double* vtkPointLabelRepresentation::GetColor()
{
  return this->GetTextProperty()->GetColor();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::SetBold(bool bold)
{
  if (this->GetBold() == bold)
  {
    return;
  }
  this->GetTextProperty()->SetBold(bold);
  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkPointLabelRepresentation::GetBold()
{
  return this->GetTextProperty()->GetBold() != 0;
}

//------------------------------------------------------------------------------
vtkTextProperty* vtkPointLabelRepresentation::GetTextProperty()
{
  return this->Mapper->GetLabelTextProperty();
}

//------------------------------------------------------------------------------
void vtkPointLabelRepresentation::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "LabelArrayName: " << this->LabelArrayName << "\n";
  os << indent << "LabelFormat: " << this->LabelFormat << "\n";
  os << indent << "Visibility: " << this->GetVisibility() << "\n";
}

VTK_ABI_NAMESPACE_END
