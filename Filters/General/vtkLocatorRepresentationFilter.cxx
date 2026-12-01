// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkLocatorRepresentationFilter.h"

#include "vtkDataAssembly.h"
#include "vtkDataSet.h"
#include "vtkGarbageCollector.h"
#include "vtkInformation.h"
#include "vtkLocator.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"
#include "vtkStringFormatter.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkLocatorRepresentationFilter);
vtkCxxSetObjectMacro(vtkLocatorRepresentationFilter, Locator, vtkLocator);

//------------------------------------------------------------------------------
vtkLocatorRepresentationFilter::vtkLocatorRepresentationFilter()
{
  this->SetNumberOfInputPorts(1);
}

//------------------------------------------------------------------------------
vtkLocatorRepresentationFilter::~vtkLocatorRepresentationFilter()
{
  this->SetLocator(nullptr);
}

//------------------------------------------------------------------------------
void vtkLocatorRepresentationFilter::AddLevel(int level)
{
  if (this->Levels.insert(level).second)
  {
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkLocatorRepresentationFilter::RemoveAllLevels()
{
  if (!this->Levels.empty())
  {
    this->Levels.clear();
    this->Modified();
  }
}

//------------------------------------------------------------------------------
vtkMTimeType vtkLocatorRepresentationFilter::GetMTime()
{
  vtkMTimeType time = this->Superclass::GetMTime();
  return this->Locator ? std::max(time, this->Locator->GetMTime()) : time;
}

//------------------------------------------------------------------------------
int vtkLocatorRepresentationFilter::FillInputPortInformation(int port, vtkInformation* info)
{
  if (!this->Superclass::FillInputPortInformation(port, info))
  {
    return 0;
  }
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkDataSet");
  return 1;
}

//------------------------------------------------------------------------------
int vtkLocatorRepresentationFilter::RequestData(
  vtkInformation*, vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  auto* input = vtkDataSet::GetData(inputVector[0]);
  auto* output = vtkPartitionedDataSetCollection::GetData(outputVector);
  if (!this->Locator)
  {
    vtkErrorMacro("Locator is nullptr.");
    return 0;
  }

  this->Locator->SetDataSet(input);
  this->Locator->Update();
  this->MaximumLevel = this->Locator->GetLevel();

  // The levels of the locator that exist, then -1 for its leaves.
  std::vector<int> levels;
  std::copy_if(this->Levels.begin(), this->Levels.end(), std::back_inserter(levels),
    [this](int level) { return level >= 0 && level <= this->MaximumLevel; });
  if (this->GenerateLeaves)
  {
    levels.push_back(-1);
  }

  vtkNew<vtkDataAssembly> assembly;
  assembly->SetRootNodeName("Root");
  output->SetDataAssembly(assembly);
  for (unsigned int entry = 0; entry < levels.size() && !this->CheckAbort(); ++entry)
  {
    vtkNew<vtkPolyData> representation;
    this->Locator->GenerateRepresentation(levels[entry], representation);
    output->SetPartition(entry, 0, representation);
    const std::string name = levels[entry] < 0 ? "Leaves" : "Level" + vtk::to_string(levels[entry]);
    assembly->AddDataSetIndex(assembly->AddNode(name.c_str()), entry);
  }
  return 1;
}

//------------------------------------------------------------------------------
void vtkLocatorRepresentationFilter::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Locator: " << this->Locator << "\n";
  os << indent << "GenerateLeaves: " << this->GenerateLeaves << "\n";
  os << indent << "MaximumLevel: " << this->MaximumLevel << "\n";
}

//------------------------------------------------------------------------------
void vtkLocatorRepresentationFilter::ReportReferences(vtkGarbageCollector* collector)
{
  this->Superclass::ReportReferences(collector);
  // The locator shares the input, so the filter is part of a reference loop.
  vtkGarbageCollectorReport(collector, this->Locator, "Locator");
}
VTK_ABI_NAMESPACE_END
