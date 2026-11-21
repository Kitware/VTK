// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkScivisDataRepresentation.h"

#include "vtkAlgorithmOutput.h"
#include "vtkCommand.h"
#include "vtkDataObject.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkObjectFactory.h"
#include "vtkPlane.h"
#include "vtkPlaneCollection.h"
#include "vtkScalarsToColors.h"
#include "vtkScivisView.h"
#include "vtkSelection.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkTrivialProducer.h"

#include <map>
#include <utility>

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
class vtkScivisDataRepresentation::Internals
{
public:
  // Shallow copies of the inputs, so that internal filters can be connected to
  // an input without holding this representation's own pipeline open. Keyed by
  // (port, connection); the input port pointer is compared, never dereferenced.
  std::map<std::pair<int, int>, std::pair<vtkAlgorithmOutput*, vtkSmartPointer<vtkTrivialProducer>>>
    InputInternal;
};

//------------------------------------------------------------------------------
vtkAlgorithmOutput* vtkScivisDataRepresentation::GetInternalOutputPort(int port, int conn)
{
  if (port >= this->GetNumberOfInputPorts() || conn >= this->GetNumberOfInputConnections(port))
  {
    vtkErrorMacro(
      "Port " << port << ", connection " << conn << " is not defined on this representation.");
    return nullptr;
  }

  const std::pair<int, int> key(port, conn);
  vtkAlgorithmOutput* input = this->GetInputConnection(port, conn);
  vtkDataObject* inputData = this->GetInputDataObject(port, conn);
  if (!inputData)
  {
    vtkErrorMacro("Port " << port << ", connection " << conn << " has produced no data yet.");
    return nullptr;
  }

  auto& cached = this->Implementation->InputInternal[key];
  if (!cached.second)
  {
    cached.second = vtkSmartPointer<vtkTrivialProducer>::New();
  }

  // The copy is stale when the input connection changed, or when the input has
  // been modified since the copy was taken.
  if (cached.first != input || cached.second->GetMTime() < inputData->GetMTime())
  {
    cached.first = input;
    auto copy = vtkSmartPointer<vtkDataObject>::Take(inputData->NewInstance());
    copy->ShallowCopy(inputData);
    cached.second->SetOutput(copy);
  }

  vtkTrivialProducer* producer = cached.second;
  producer->GetOutputPortInformation(0)->Set(
    vtkDataObject::DATA_TYPE_NAME(), producer->GetOutputDataObject(0)->GetClassName());
  return producer->GetOutputPort();
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::Select(vtkScivisView* view, vtkSelection* selection, bool extend)
{
  if (!this->Selectable)
  {
    return;
  }
  vtkSelection* converted = this->ConvertSelection(view, selection);
  if (converted)
  {
    this->UpdateSelection(converted, extend);
    if (converted != selection)
    {
      converted->Delete();
    }
  }
}

//------------------------------------------------------------------------------
vtkSelection* vtkScivisDataRepresentation::ConvertSelection(
  vtkScivisView* vtkNotUsed(view), vtkSelection* selection)
{
  return selection;
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::UpdateSelection(vtkSelection* selection, bool extend)
{
  if (extend && this->CurrentSelection)
  {
    selection->Union(this->CurrentSelection);
  }
  this->CurrentSelection = selection;
  this->InvokeEvent(vtkCommand::SelectionChangedEvent, reinterpret_cast<void*>(selection));
}

//------------------------------------------------------------------------------
vtkSelection* vtkScivisDataRepresentation::GetCurrentSelection()
{
  return this->CurrentSelection;
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::AddClippingPlane(vtkPlane* plane)
{
  if (!plane || this->ClippingPlanes->IsItemPresent(plane))
  {
    return;
  }
  this->ClippingPlanes->AddItem(plane);
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::RemoveClippingPlane(vtkPlane* plane)
{
  if (!plane || !this->ClippingPlanes->IsItemPresent(plane))
  {
    return;
  }
  this->ClippingPlanes->RemoveItem(plane);
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::RemoveAllClippingPlanes()
{
  if (this->ClippingPlanes->GetNumberOfItems() == 0)
  {
    return;
  }
  this->ClippingPlanes->RemoveAllItems();
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetClippingPlanes(vtkPlaneCollection* planes)
{
  // Copy rather than adopt: a subclass has already handed this collection to
  // its mapper, and replacing it here would leave the mapper following the old
  // one.
  this->ClippingPlanes->RemoveAllItems();
  if (planes)
  {
    planes->InitTraversal();
    while (vtkPlane* plane = planes->GetNextItem())
    {
      this->ClippingPlanes->AddItem(plane);
    }
  }
  this->Modified();
}

//------------------------------------------------------------------------------
vtkPlaneCollection* vtkScivisDataRepresentation::GetClippingPlanes()
{
  return this->ClippingPlanes;
}

//------------------------------------------------------------------------------
int vtkScivisDataRepresentation::GetNumberOfClippingPlanes()
{
  return this->ClippingPlanes->GetNumberOfItems();
}

//------------------------------------------------------------------------------
vtkScivisDataRepresentation::vtkScivisDataRepresentation()
{
  this->Implementation = new Internals();
  this->Selectable = true;
  this->ColorArrayAssociation = vtkDataObject::FIELD_ASSOCIATION_POINTS_THEN_CELLS;
}

//------------------------------------------------------------------------------
vtkScivisDataRepresentation::~vtkScivisDataRepresentation()
{
  this->SetColorArrayName(nullptr);
  delete this->Implementation;
}

//------------------------------------------------------------------------------
bool vtkScivisDataRepresentation::HasTemporalInput()
{
  using SDDP = vtkStreamingDemandDrivenPipeline;
  for (int port = 0; port < this->GetNumberOfInputPorts(); ++port)
  {
    for (int conn = 0; conn < this->GetNumberOfInputConnections(port); ++conn)
    {
      vtkInformation* info = this->GetInputInformation(port, conn);
      if (info && (info->Has(SDDP::TIME_STEPS()) || info->Has(SDDP::TIME_RANGE())))
      {
        return true;
      }
    }
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetUpdateTime(double time)
{
  if (this->UpdateTimeValid && this->UpdateTime == time)
  {
    return;
  }
  this->UpdateTime = time;
  this->UpdateTimeValid = true;
  // Without a change in modified time the pipeline would not ask upstream
  // again, so a temporal input would keep showing the previous time.  Static
  // data has nothing to re-execute.
  if (this->HasTemporalInput())
  {
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::ResetUpdateTime()
{
  if (!this->UpdateTimeValid)
  {
    return;
  }
  this->UpdateTimeValid = false;
  using SDDP = vtkStreamingDemandDrivenPipeline;
  for (int port = 0; port < this->GetNumberOfInputPorts(); ++port)
  {
    for (int conn = 0; conn < this->GetNumberOfInputConnections(port); ++conn)
    {
      if (vtkInformation* info = this->GetInputInformation(port, conn))
      {
        info->Remove(SDDP::UPDATE_TIME_STEP());
      }
    }
  }
  if (this->HasTemporalInput())
  {
    this->Modified();
  }
}

//------------------------------------------------------------------------------
int vtkScivisDataRepresentation::RequestUpdateExtent(
  vtkInformation* request, vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  if (!this->Superclass::RequestUpdateExtent(request, inputVector, outputVector))
  {
    return 0;
  }
  return this->RequestUpdateTime(request, inputVector, outputVector);
}

//------------------------------------------------------------------------------
int vtkScivisDataRepresentation::RequestUpdateTime(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** inputVector, vtkInformationVector* vtkNotUsed(outputVector))
{
  if (!this->UpdateTimeValid)
  {
    return 1;
  }
  for (int port = 0; port < this->GetNumberOfInputPorts(); ++port)
  {
    for (int conn = 0; conn < inputVector[port]->GetNumberOfInformationObjects(); ++conn)
    {
      inputVector[port]->GetInformationObject(conn)->Set(
        vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP(), this->UpdateTime);
    }
  }
  return 1;
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetColorArrayAssociation(int association)
{
  switch (association)
  {
    case vtkDataObject::FIELD_ASSOCIATION_POINTS:
    case vtkDataObject::FIELD_ASSOCIATION_CELLS:
    case vtkDataObject::FIELD_ASSOCIATION_NONE:
    case vtkDataObject::FIELD_ASSOCIATION_POINTS_THEN_CELLS:
      break;
    default:
      vtkWarningMacro("Cannot color by an array with association " << association
                                                                   << "; use points, cells, "
                                                                      "points then cells, or "
                                                                      "none (field data).");
      return;
  }
  if (this->ColorArrayAssociation != association)
  {
    this->ColorArrayAssociation = association;
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetColorArrayAssociationToPoints()
{
  this->SetColorArrayAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetColorArrayAssociationToCells()
{
  this->SetColorArrayAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetColorArrayAssociationToNone()
{
  this->SetColorArrayAssociation(vtkDataObject::FIELD_ASSOCIATION_NONE);
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::SetColorArrayAssociationToPointsThenCells()
{
  this->SetColorArrayAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS_THEN_CELLS);
}

//------------------------------------------------------------------------------
void vtkScivisDataRepresentation::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "UpdateTime: " << this->UpdateTime << (this->UpdateTimeValid ? "" : " (not set)")
     << "\n";
  os << indent << "Selectable: " << this->Selectable << "\n";
  os << indent << "ColorArrayName: " << (this->ColorArrayName ? this->ColorArrayName : "(none)")
     << "\n";
  os << indent << "ColorArrayAssociation: " << this->ColorArrayAssociation << "\n";
  os << indent << "ColorArrayComponent: " << this->ColorArrayComponent << "\n";
  os << indent << "CurrentSelection: " << this->CurrentSelection << "\n";
  os << indent << "NumberOfClippingPlanes: " << this->GetNumberOfClippingPlanes() << "\n";
}

VTK_ABI_NAMESPACE_END
