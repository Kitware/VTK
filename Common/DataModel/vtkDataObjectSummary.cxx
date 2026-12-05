// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkDataObjectSummary.h"

#include "vtkMath.h"
#include "vtkObjectFactory.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkDataObjectSummary);

struct vtkDataObjectSummary::vtkInternals
{
  struct Array
  {
    std::string Name;
    int Association = 0;
    int Components = 1;
    int DataType = 0;
    std::map<int, std::pair<double, double>> Ranges; // by component, -1 the magnitude
  };

  double Bounds[6];
  std::map<int, vtkIdType> Counts;
  std::vector<Array> Arrays;

  vtkInternals() { vtkMath::UninitializeBounds(this->Bounds); }
  bool Valid(int index) const
  {
    return index >= 0 && index < static_cast<int>(this->Arrays.size());
  }
};

//------------------------------------------------------------------------------
vtkDataObjectSummary::vtkDataObjectSummary()
  : Internals(new vtkInternals)
{
}

//------------------------------------------------------------------------------
vtkDataObjectSummary::~vtkDataObjectSummary()
{
  this->SetKind(nullptr);
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::Initialize()
{
  this->SetKind(nullptr);
  this->Internals.reset(new vtkInternals);
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::SetBounds(const double bounds[6])
{
  std::copy(bounds, bounds + 6, this->Internals->Bounds);
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::SetBounds(
  double xmin, double xmax, double ymin, double ymax, double zmin, double zmax)
{
  const double bounds[6] = { xmin, xmax, ymin, ymax, zmin, zmax };
  this->SetBounds(bounds);
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::GetBounds(double bounds[6])
{
  std::copy(this->Internals->Bounds, this->Internals->Bounds + 6, bounds);
}

//------------------------------------------------------------------------------
bool vtkDataObjectSummary::HasBounds()
{
  return vtkMath::AreBoundsInitialized(this->Internals->Bounds);
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::SetNumberOfElements(int association, vtkIdType count)
{
  this->Internals->Counts[association] = count;
  this->Modified();
}

//------------------------------------------------------------------------------
vtkIdType vtkDataObjectSummary::GetNumberOfElements(int association)
{
  auto found = this->Internals->Counts.find(association);
  return found == this->Internals->Counts.end() ? -1 : found->second;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::FindArray(const char* name, int association)
{
  if (!name)
  {
    return -1;
  }
  const auto& arrays = this->Internals->Arrays;
  for (size_t i = 0; i < arrays.size(); ++i)
  {
    if (arrays[i].Association == association && arrays[i].Name == name)
    {
      return static_cast<int>(i);
    }
  }
  return -1;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::AddArray(
  const char* name, int association, int numberOfComponents, int dataType)
{
  if (!name)
  {
    return -1;
  }
  int index = this->FindArray(name, association);
  if (index < 0)
  {
    index = static_cast<int>(this->Internals->Arrays.size());
    this->Internals->Arrays.emplace_back();
  }
  auto& array = this->Internals->Arrays[index];
  array.Name = name;
  array.Association = association;
  array.Components = numberOfComponents;
  array.DataType = dataType;
  array.Ranges.clear();
  this->Modified();
  return index;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::GetNumberOfArrays()
{
  return static_cast<int>(this->Internals->Arrays.size());
}

//------------------------------------------------------------------------------
const char* vtkDataObjectSummary::GetArrayName(int index)
{
  return this->Internals->Valid(index) ? this->Internals->Arrays[index].Name.c_str() : nullptr;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::GetArrayAssociation(int index)
{
  return this->Internals->Valid(index) ? this->Internals->Arrays[index].Association : -1;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::GetArrayNumberOfComponents(int index)
{
  return this->Internals->Valid(index) ? this->Internals->Arrays[index].Components : 0;
}

//------------------------------------------------------------------------------
int vtkDataObjectSummary::GetArrayDataType(int index)
{
  return this->Internals->Valid(index) ? this->Internals->Arrays[index].DataType : 0;
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::SetArrayRange(int index, int component, double minimum, double maximum)
{
  if (this->Internals->Valid(index))
  {
    this->Internals->Arrays[index].Ranges[component] = { minimum, maximum };
    this->Modified();
  }
}

//------------------------------------------------------------------------------
bool vtkDataObjectSummary::GetArrayRange(int index, int component, double range[2])
{
  if (!this->Internals->Valid(index))
  {
    return false;
  }
  const auto& ranges = this->Internals->Arrays[index].Ranges;
  auto found = ranges.find(component);
  if (found == ranges.end())
  {
    return false;
  }
  range[0] = found->second.first;
  range[1] = found->second.second;
  return true;
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::Merge(vtkDataObjectSummary* other)
{
  if (!other || other == this)
  {
    return;
  }
  // An unset kind takes the other's; two set kinds that differ leave it empty.
  if (!this->Kind)
  {
    this->SetKind(other->Kind);
  }
  else if (other->Kind && std::strcmp(this->Kind, other->Kind) != 0)
  {
    this->SetKind("");
  }
  if (other->HasBounds())
  {
    double* mine = this->Internals->Bounds;
    const double* theirs = other->Internals->Bounds;
    if (!this->HasBounds())
    {
      std::copy(theirs, theirs + 6, mine);
    }
    else
    {
      for (int k = 0; k < 3; ++k)
      {
        mine[2 * k] = std::min(mine[2 * k], theirs[2 * k]);
        mine[2 * k + 1] = std::max(mine[2 * k + 1], theirs[2 * k + 1]);
      }
    }
  }
  for (const auto& count : other->Internals->Counts)
  {
    vtkIdType& mine = this->Internals->Counts[count.first];
    mine = (mine < 0 ? 0 : mine) + std::max<vtkIdType>(count.second, 0);
  }
  for (const auto& theirs : other->Internals->Arrays)
  {
    int index = this->FindArray(theirs.Name.c_str(), theirs.Association);
    if (index < 0)
    {
      this->Internals->Arrays.push_back(theirs);
      continue;
    }
    auto& mine = this->Internals->Arrays[index];
    // As in ParaView's data information, an array with more components in one piece than in
    // another gets the larger number; the data type stays this summary's.
    mine.Components = std::max(mine.Components, theirs.Components);
    for (const auto& range : theirs.Ranges)
    {
      auto found = mine.Ranges.find(range.first);
      if (found == mine.Ranges.end())
      {
        mine.Ranges[range.first] = range.second;
      }
      else
      {
        found->second.first = std::min(found->second.first, range.second.first);
        found->second.second = std::max(found->second.second, range.second.second);
      }
    }
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkDataObjectSummary::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Kind: " << (this->Kind ? this->Kind : "(none)") << endl;
  const double* b = this->Internals->Bounds;
  os << indent << "Bounds: ";
  if (this->HasBounds())
  {
    os << "(" << b[0] << ", " << b[1] << ") (" << b[2] << ", " << b[3] << ") (" << b[4] << ", "
       << b[5] << ")" << endl;
  }
  else
  {
    os << "(none)" << endl;
  }
  for (const auto& count : this->Internals->Counts)
  {
    os << indent << "Elements of association " << count.first << ": " << count.second << endl;
  }
  for (const auto& array : this->Internals->Arrays)
  {
    os << indent << "Array " << array.Name << ": association " << array.Association << ", "
       << array.Components << " components, type " << array.DataType;
    for (const auto& range : array.Ranges)
    {
      os << ", range[" << range.first << "] " << range.second.first << ".." << range.second.second;
    }
    os << endl;
  }
}
VTK_ABI_NAMESPACE_END
