// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkWebGPUAMRMapper.h"
#include "Private/vtkWebGPUAMRMapperInternals.h"
#include "vtkExecutive.h"
#include "vtkHyperTreeGrid.h"
#include "vtkInformation.h"
#include "vtkObjectFactory.h"
#include "vtkOverlappingAMR.h"
#include "vtkRenderer.h"
#include "vtkVolume.h"

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkWebGPUAMRMapper);

//------------------------------------------------------------------------------
vtkWebGPUAMRMapper::vtkWebGPUAMRMapper()
{
  this->Internals = vtkSmartPointer<vtkWebGPUAMRMapperInternals>::New();
}

//------------------------------------------------------------------------------
vtkWebGPUAMRMapper::~vtkWebGPUAMRMapper() = default;

//------------------------------------------------------------------------------
int vtkWebGPUAMRMapper::FillInputPortInformation(int port, vtkInformation* info)
{
  if (port == 0)
  {
    info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkHyperTreeGrid");
    info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkOverlappingAMR");
    return 1;
  }
  return 0;
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::SetInputData(vtkDataObject* input)
{
  if (vtkHyperTreeGrid* hyperTreeGrid = vtkHyperTreeGrid::SafeDownCast(input))
  {
    this->SetInputData(hyperTreeGrid);
  }
  else if (vtkOverlappingAMR* amr = vtkOverlappingAMR::SafeDownCast(input))
  {
    this->SetInputData(amr);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::SetInputData(vtkOverlappingAMR* input)
{
  this->SetInputDataInternal(0, input);
  this->Internals->SetInput(input);
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::SetInputData(vtkHyperTreeGrid* input)
{
  this->SetInputDataInternal(0, input);
  this->Internals->SetInput(input);
}

//------------------------------------------------------------------------------
vtkHyperTreeGrid* vtkWebGPUAMRMapper::GetInput()
{
  if (this->GetNumberOfInputConnections(0) < 1)
  {
    return nullptr;
  }
  return vtkHyperTreeGrid::SafeDownCast(this->GetExecutive()->GetInputData(0, 0));
}

//------------------------------------------------------------------------------
vtkHyperTreeGrid* vtkWebGPUAMRMapper::GetInput(int port)
{
  if (this->GetNumberOfInputConnections(0) < 1)
  {
    return nullptr;
  }

  return vtkHyperTreeGrid::SafeDownCast(this->GetExecutive()->GetInputData(port, 0));
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::Render(vtkRenderer* renderer, vtkVolume* vol)
{
  // Check if we have any valid input (HTG or AMR)
  if (this->GetNumberOfInputConnections(0) < 1)
  {
    return;
  }

  vtkDataObject* input = this->GetExecutive()->GetInputData(0, 0);
  if (!input)
  {
    return;
  }

  this->Internals->SetInterfaceRenderEnabled(this->InterfaceRenderEnabled);
  this->Internals->SetSamplingRate(this->SamplingRate);
  this->Internals->SetMaxTraversalDepth(this->MaxTraversalDepth);
  this->Internals->Render(renderer, vol);
}

//------------------------------------------------------------------------------
double* vtkWebGPUAMRMapper::GetBounds()
{
  vtkHyperTreeGrid* htgInput = this->GetInput();
  if (htgInput)
  {
    htgInput->GetBounds(this->Bounds);
    return this->Bounds;
  }

  // Check for AMR input
  if (this->GetNumberOfInputConnections(0) >= 1)
  {
    vtkDataObject* input = this->GetExecutive()->GetInputData(0, 0);
    if (auto* amr = vtkOverlappingAMR::SafeDownCast(input))
    {
      amr->GetBounds(this->Bounds);
      return this->Bounds;
    }
  }

  return this->Superclass::GetBounds();
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::GetBounds(double bounds[6])
{
  this->GetBounds();
  for (int i = 0; i < 6; i++)
  {
    bounds[i] = this->Bounds[i];
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUAMRMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent.GetNextIndent());
  os << indent << "InterfaceRenderEnabled: " << (InterfaceRenderEnabled ? "on" : "off")
     << std::endl;
}
