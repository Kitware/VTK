// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Converts vtkMultiBlockDataSets to vtkPartitionedDataSetCollections and back
// with vtkConvertToPartitionedDataSetCollection and
// vtkConvertToMultiBlockDataSet, and checks that nothing is lost: block and
// piece names, other metadata, field data, null and empty blocks, nesting,
// vtkMultiPieceDataSet pieces, and every kind of leaf (vtkDataSet subclasses,
// vtkHyperTreeGrid and non-dataset objects).
//
// The cases cover every leaf type in every position, every ordered pair of
// child kinds, a few edge cases, and random trees from a fixed seed. Losses
// are grouped by category, with a count and the first example of each.
//
// It also checks that every composite id of the multiblock maps, through
// vtkDataAssemblyUtilities::GetSelectorsForCompositeIds, to a selector that
// picks exactly the matching entries of the collection, and back through
// GetSelectedCompositeIds. A piece of a vtkMultiPieceDataSet can only be
// selected with its whole multipiece, as documented.
//
// A nested vtkMultiBlockDataSet has no entry in the collection, only a node in
// its vtkDataAssembly, which keeps its metadata and field data as text, so the
// cases use every key type and array type that can be written as text.
#include "vtkBitArray.h"
#include "vtkCompositeDataSet.h"
#include "vtkConvertToMultiBlockDataSet.h"
#include "vtkConvertToPartitionedDataSetCollection.h"
#include "vtkDataArray.h"
#include "vtkDataAssembly.h"
#include "vtkDataAssemblyUtilities.h"
#include "vtkDataObjectTree.h"
#include "vtkDataObjectTreeIterator.h"
#include "vtkDataObjectTypes.h"
#include "vtkDoubleArray.h"
#include "vtkFieldData.h"
#include "vtkInformation.h"
#include "vtkInformationDoubleKey.h"
#include "vtkInformationDoubleVectorKey.h"
#include "vtkInformationIdTypeKey.h"
#include "vtkInformationInformationKey.h"
#include "vtkInformationInformationVectorKey.h"
#include "vtkInformationIntegerKey.h"
#include "vtkInformationIntegerVectorKey.h"
#include "vtkInformationIterator.h"
#include "vtkInformationKeyVectorKey.h"
#include "vtkInformationStringKey.h"
#include "vtkInformationStringVectorKey.h"
#include "vtkInformationUnsignedLongKey.h"
#include "vtkInformationVariantKey.h"
#include "vtkInformationVariantVectorKey.h"
#include "vtkInformationVector.h"
#include "vtkIntArray.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkMultiPieceDataSet.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkSmartPointer.h"
#include "vtkStringArray.h"
#include "vtkStringFormatter.h"
#include "vtkTypeUInt64Array.h"
#include "vtkVariantArray.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace
{
// Every non-composite type a vtkMultiBlockDataSet block or a
// vtkMultiPieceDataSet piece can hold, one per family.
const std::array<const char*, 10> LeafTypes = { "vtkPolyData", "vtkUnstructuredGrid",
  "vtkImageData", "vtkRectilinearGrid", "vtkStructuredGrid", "vtkExplicitStructuredGrid",
  "vtkHyperTreeGrid", "vtkTable", "vtkDirectedGraph", "vtkMolecule" };

int NextLeafId = 0;

vtkSmartPointer<vtkIntArray> MakeIntArray(const char* name, int value)
{
  auto array = vtkSmartPointer<vtkIntArray>::New();
  array->SetName(name);
  array->InsertNextValue(value);
  return array;
}

// Each leaf carries a unique "leaf_id" field array, so a lost, swapped or
// reordered leaf shows up as a mismatch.
vtkSmartPointer<vtkDataObject> MakeLeaf(const char* type)
{
  auto leaf = vtk::TakeSmartPointer(vtkDataObjectTypes::NewDataObject(type));
  if (!leaf)
  {
    std::cerr << "Cannot create a " << type << "\n";
    std::abort();
  }
  leaf->GetFieldData()->AddArray(MakeIntArray("leaf_id", NextLeafId++));
  return leaf;
}

void SetName(vtkInformation* metadata, const char* name)
{
  metadata->Set(vtkCompositeDataSet::NAME(), name);
}

// Test keys of the types that no common key has. Each key registers itself
// and is deleted at exit.
vtkInformationIdTypeKey* IdTypeKey = new vtkInformationIdTypeKey("ID_TYPE", "TestKeys");
vtkInformationUnsignedLongKey* UnsignedLongKey =
  new vtkInformationUnsignedLongKey("UNSIGNED_LONG", "TestKeys");
vtkInformationVariantKey* VariantKey = new vtkInformationVariantKey("VARIANT", "TestKeys");
vtkInformationVariantVectorKey* VariantVectorKey =
  new vtkInformationVariantVectorKey("VARIANT_VECTOR", "TestKeys");
vtkInformationStringVectorKey* StringVectorKey =
  new vtkInformationStringVectorKey("STRING_VECTOR", "TestKeys");
vtkInformationKeyVectorKey* KeyVectorKey = new vtkInformationKeyVectorKey("KEY_VECTOR", "TestKeys");
vtkInformationInformationKey* InformationKey =
  new vtkInformationInformationKey("INFORMATION", "TestKeys");
vtkInformationInformationVectorKey* InformationVectorKey =
  new vtkInformationInformationVectorKey("INFORMATION_VECTOR", "TestKeys");

const int ExtraExtent[6] = { 0, 4, -2, 3, 1, 1 };
const double ExtraSpacing[3] = { 0.1, 1e-300, -2.5 };

// One key of each type a nested vtkMultiBlockDataSet keeps in its node.
void SetExtraKey(vtkInformation* metadata)
{
  metadata->Set(vtkCompositeDataSet::CURRENT_PROCESS_CAN_LOAD_BLOCK(), 1);
  metadata->Set(vtkDataObject::FIELD_NAME(), "field name with spaces & <xml>");
  metadata->Set(vtkDataObject::DATA_TIME_STEP(), 0.1);
  metadata->Set(vtkDataObject::PIECE_EXTENT(), ExtraExtent, 6);
  metadata->Set(vtkDataObject::SPACING(), ExtraSpacing, 3);
  IdTypeKey->Set(metadata, std::numeric_limits<vtkIdType>::max());
  UnsignedLongKey->Set(metadata, std::numeric_limits<unsigned long>::max());
  VariantKey->Set(metadata, vtkVariant(static_cast<short>(-7)));
  VariantVectorKey->Append(metadata, vtkVariant("a b%"));
  VariantVectorKey->Append(metadata, vtkVariant(2.5f));
  VariantVectorKey->Append(metadata, vtkVariant());
  StringVectorKey->Append(metadata, "");
  StringVectorKey->Append(metadata, "two words");
  KeyVectorKey->Append(metadata, vtkDataObject::FIELD_NAME());
  KeyVectorKey->Append(metadata, IdTypeKey);
  vtkNew<vtkInformation> nested;
  nested->Set(vtkDataObject::FIELD_NAME(), "nested");
  InformationKey->Set(metadata, nested);
  vtkNew<vtkInformationVector> vector;
  for (int i = 0; i < 2; ++i)
  {
    vtkNew<vtkInformation> item;
    item->Set(vtkDataObject::DATA_PIECE_NUMBER(), i);
    vector->Append(item);
  }
  InformationVectorKey->Set(metadata, vector);
}

// The four positions a leaf can take: a top-level block, a block of a nested
// multiblock, a piece of a top-level multipiece, and a piece of a multipiece
// inside a nested multiblock.
vtkSmartPointer<vtkMultiBlockDataSet> PlaceLeaf(
  vtkDataObject* leaf, int position, bool withMetaData)
{
  auto root = vtkSmartPointer<vtkMultiBlockDataSet>::New();
  vtkMultiBlockDataSet* parent = root;
  if (position == 1 || position == 3)
  {
    vtkNew<vtkMultiBlockDataSet> nested;
    root->SetBlock(0, nested);
    if (withMetaData)
    {
      SetName(root->GetMetaData(0u), "nested");
      SetExtraKey(root->GetMetaData(0u));
    }
    parent = nested;
  }

  if (position >= 2)
  {
    vtkNew<vtkMultiPieceDataSet> pieces;
    pieces->SetPiece(0, leaf);
    if (withMetaData)
    {
      SetName(pieces->GetMetaData(0u), "piece");
      SetExtraKey(pieces->GetMetaData(0u));
    }
    parent->SetBlock(0, pieces);
  }
  else
  {
    parent->SetBlock(0, leaf);
  }
  if (withMetaData)
  {
    SetName(parent->GetMetaData(0u), "leaf block");
    SetExtraKey(parent->GetMetaData(0u));
  }
  return root;
}

const std::array<const char*, 4> PositionNames = { "top-level block", "nested block",
  "top-level piece", "nested piece" };

std::string CurrentCase;
int NumberOfLossesInCase = 0;
int NumberOfEmptyEntries = 0;
int NumberOfNullPartitions = 0;

// Counts both forms a missing dataset can take in a PDC, and returns the
// number of entries without partitions in this one.
int CountNullForms(vtkPartitionedDataSetCollection* pdc)
{
  int numberOfEmptyEntries = 0;
  for (unsigned int i = 0; i < pdc->GetNumberOfPartitionedDataSets(); ++i)
  {
    const unsigned int numberOfPartitions = pdc->GetNumberOfPartitions(i);
    if (numberOfPartitions == 0)
    {
      ++numberOfEmptyEntries;
    }
    for (unsigned int p = 0; p < numberOfPartitions; ++p)
    {
      if (!pdc->GetPartitionAsDataObject(i, p))
      {
        ++NumberOfNullPartitions;
      }
    }
  }
  NumberOfEmptyEntries += numberOfEmptyEntries;
  return numberOfEmptyEntries;
}

vtkSmartPointer<vtkMultiBlockDataSet> RoundTrip(
  vtkMultiBlockDataSet* input, int& numberOfEmptyEntries)
{
  vtkNew<vtkConvertToPartitionedDataSetCollection> toPDC;
  toPDC->SetInputDataObject(input);
  toPDC->Update();
  numberOfEmptyEntries = CountNullForms(toPDC->GetOutput());

  vtkNew<vtkConvertToMultiBlockDataSet> toMB;
  toMB->SetInputConnection(toPDC->GetOutputPort());
  toMB->Update();
  return toMB->GetOutput();
}

// Only an empty vtkMultiPieceDataSet may give an entry without partitions: a
// null block must give one null partition, so that the structure is the same
// on all ranks of a distributed dataset.
int CountEmptyMultiPieces(vtkDataObject* dobj)
{
  if (auto mp = vtkMultiPieceDataSet::SafeDownCast(dobj))
  {
    return mp->GetNumberOfPieces() == 0 ? 1 : 0;
  }
  int count = 0;
  if (auto mb = vtkMultiBlockDataSet::SafeDownCast(dobj))
  {
    for (unsigned int i = 0; i < mb->GetNumberOfBlocks(); ++i)
    {
      count += CountEmptyMultiPieces(mb->GetBlock(i));
    }
  }
  return count;
}

struct LossCategory
{
  int Count = 0;
  std::string FirstExample;
};

std::map<std::string, LossCategory> Losses;

void ReportLoss(const std::string& category, const std::string& path, const std::string& detail)
{
  LossCategory& loss = Losses[category];
  if (loss.Count++ == 0)
  {
    loss.FirstExample = CurrentCase + ", " + path + ": " + detail;
  }
  ++NumberOfLossesInCase;
}

std::string Describe(vtkDataObject* dobj)
{
  if (!dobj)
  {
    return "null";
  }
  std::string description = dobj->GetClassName();
  if (auto id = vtkIntArray::SafeDownCast(dobj->GetFieldData()->GetArray("leaf_id")))
  {
    description += " #" + vtk::to_string(id->GetValue(0));
  }
  return description;
}

bool IsSameVariant(const vtkVariant& expected, const vtkVariant& actual)
{
  return expected.IsValid() == actual.IsValid() &&
    (!expected.IsValid() || (expected.GetType() == actual.GetType() && expected == actual));
}

bool IsSameInformation(vtkInformation* expected, vtkInformation* actual);

// Compares the value of a key; a key that holds another object is not
// compared.
bool IsSameValue(vtkInformation* expected, vtkInformation* actual, vtkInformationKey* key)
{
  if (!actual->Has(key))
  {
    return false;
  }
  if (auto stringKey = vtkInformationStringKey::SafeDownCast(key))
  {
    return std::string(stringKey->Get(expected)) == stringKey->Get(actual);
  }
  if (auto integerKey = vtkInformationIntegerKey::SafeDownCast(key))
  {
    return integerKey->Get(expected) == integerKey->Get(actual);
  }
  if (auto idTypeKey = vtkInformationIdTypeKey::SafeDownCast(key))
  {
    return idTypeKey->Get(expected) == idTypeKey->Get(actual);
  }
  if (auto unsignedLongKey = vtkInformationUnsignedLongKey::SafeDownCast(key))
  {
    return unsignedLongKey->Get(expected) == unsignedLongKey->Get(actual);
  }
  if (auto doubleKey = vtkInformationDoubleKey::SafeDownCast(key))
  {
    return doubleKey->Get(expected) == doubleKey->Get(actual);
  }
  if (auto variantKey = vtkInformationVariantKey::SafeDownCast(key))
  {
    return IsSameVariant(variantKey->Get(expected), variantKey->Get(actual));
  }
  if (auto integerVectorKey = vtkInformationIntegerVectorKey::SafeDownCast(key))
  {
    const int length = integerVectorKey->Length(expected);
    return length == integerVectorKey->Length(actual) &&
      std::equal(integerVectorKey->Get(expected), integerVectorKey->Get(expected) + length,
        integerVectorKey->Get(actual));
  }
  if (auto doubleVectorKey = vtkInformationDoubleVectorKey::SafeDownCast(key))
  {
    const int length = doubleVectorKey->Length(expected);
    return length == doubleVectorKey->Length(actual) &&
      std::equal(doubleVectorKey->Get(expected), doubleVectorKey->Get(expected) + length,
        doubleVectorKey->Get(actual));
  }
  if (auto variantVectorKey = vtkInformationVariantVectorKey::SafeDownCast(key))
  {
    const int length = variantVectorKey->Length(expected);
    return length == variantVectorKey->Length(actual) &&
      std::equal(variantVectorKey->Get(expected), variantVectorKey->Get(expected) + length,
        variantVectorKey->Get(actual), IsSameVariant);
  }
  if (auto stringVectorKey = vtkInformationStringVectorKey::SafeDownCast(key))
  {
    const int length = stringVectorKey->Length(expected);
    bool same = length == stringVectorKey->Length(actual);
    for (int i = 0; same && i < length; ++i)
    {
      same = std::string(stringVectorKey->Get(expected, i)) == stringVectorKey->Get(actual, i);
    }
    return same;
  }
  if (auto keyVectorKey = vtkInformationKeyVectorKey::SafeDownCast(key))
  {
    const int length = keyVectorKey->Length(expected);
    return length == keyVectorKey->Length(actual) &&
      std::equal(keyVectorKey->Get(expected), keyVectorKey->Get(expected) + length,
        keyVectorKey->Get(actual));
  }
  if (auto informationKey = vtkInformationInformationKey::SafeDownCast(key))
  {
    return IsSameInformation(informationKey->Get(expected), informationKey->Get(actual));
  }
  if (auto informationVectorKey = vtkInformationInformationVectorKey::SafeDownCast(key))
  {
    vtkInformationVector* expectedVector = informationVectorKey->Get(expected);
    vtkInformationVector* actualVector = informationVectorKey->Get(actual);
    const int count = expectedVector->GetNumberOfInformationObjects();
    bool same = count == actualVector->GetNumberOfInformationObjects();
    for (int i = 0; same && i < count; ++i)
    {
      same = IsSameInformation(
        expectedVector->GetInformationObject(i), actualVector->GetInformationObject(i));
    }
    return same;
  }
  return true;
}

// Whether every key of the expected information is in the actual one, with
// the same value.
bool IsSameInformation(vtkInformation* expected, vtkInformation* actual)
{
  if (!expected || !actual)
  {
    return expected == actual;
  }
  vtkNew<vtkInformationIterator> iter;
  iter->SetInformationWeak(expected);
  for (iter->InitTraversal(); !iter->IsDoneWithTraversal(); iter->GoToNextItem())
  {
    if (!IsSameValue(expected, actual, iter->GetCurrentKey()))
    {
      return false;
    }
  }
  return true;
}

// What differs between two arrays (class, shape, component names, values or
// information), or an empty string. An array may come back as a subclass, such
// as a vtkIntArray as a vtkTypeInt32Array: arrays are rebuilt from their data
// type with vtkAbstractArray::CreateArray.
std::string GetArrayDifference(vtkAbstractArray* expected, vtkAbstractArray* actual)
{
  if (!actual->IsA(expected->GetClassName()))
  {
    return std::string("class ") + actual->GetClassName();
  }
  if (expected->GetNumberOfComponents() != actual->GetNumberOfComponents() ||
    expected->GetNumberOfTuples() != actual->GetNumberOfTuples())
  {
    return "shape " + vtk::to_string(actual->GetNumberOfComponents()) + "x" +
      vtk::to_string(actual->GetNumberOfTuples());
  }
  for (int c = 0; c < expected->GetNumberOfComponents(); ++c)
  {
    const char* expectedName = expected->GetComponentName(c);
    const char* actualName = actual->GetComponentName(c);
    if ((expectedName == nullptr) != (actualName == nullptr) ||
      (expectedName && std::string(expectedName) != actualName))
    {
      return "component name " + vtk::to_string(c);
    }
  }
  for (vtkIdType i = 0; i < expected->GetNumberOfValues(); ++i)
  {
    const vtkVariant expectedValue = expected->GetVariantValue(i);
    const vtkVariant actualValue = actual->GetVariantValue(i);
    if (!IsSameVariant(expectedValue, actualValue))
    {
      return "value " + vtk::to_string(i) + " \"" + expectedValue.ToString() +
        "\" came back as \"" + actualValue.ToString() + "\"";
    }
  }
  if (expected->HasInformation() &&
    !IsSameInformation(expected->GetInformation(), actual->GetInformation()))
  {
    return "information";
  }
  return std::string();
}

void CompareFieldData(vtkDataObject* expected, vtkDataObject* actual, const std::string& path)
{
  vtkFieldData* expectedFD = expected->GetFieldData();
  vtkFieldData* actualFD = actual->GetFieldData();
  const std::string category = path == "root"
    ? std::string("field data on the root")
    : std::string("field data on ") + expected->GetClassName();
  for (int i = 0; i < expectedFD->GetNumberOfArrays(); ++i)
  {
    const char* name = expectedFD->GetArrayName(i);
    vtkAbstractArray* actualArray = actualFD->GetAbstractArray(name);
    if (!actualArray)
    {
      ReportLoss(category + " lost", path, std::string("array ") + name);
    }
    else
    {
      const std::string difference =
        GetArrayDifference(expectedFD->GetAbstractArray(i), actualArray);
      if (!difference.empty())
      {
        ReportLoss(category + " changed", path, std::string("array ") + name + ": " + difference);
      }
    }
  }
}

void CompareMetaData(vtkInformation* expected, vtkInformation* actual, const std::string& owner,
  const std::string& path)
{
  if (expected->Has(vtkCompositeDataSet::NAME()))
  {
    const std::string name = expected->Get(vtkCompositeDataSet::NAME());
    const std::string kind = owner + (name.empty() ? " empty name" : " name");
    if (!actual || !actual->Has(vtkCompositeDataSet::NAME()))
    {
      ReportLoss(kind + " lost", path, "\"" + name + "\"");
    }
    else if (name != actual->Get(vtkCompositeDataSet::NAME()))
    {
      ReportLoss(kind + " changed", path,
        "\"" + name + "\" came back as \"" + actual->Get(vtkCompositeDataSet::NAME()) + "\"");
    }
  }
  vtkNew<vtkInformationIterator> iter;
  iter->SetInformationWeak(expected);
  for (iter->InitTraversal(); !iter->IsDoneWithTraversal(); iter->GoToNextItem())
  {
    vtkInformationKey* key = iter->GetCurrentKey();
    if (key == vtkCompositeDataSet::NAME())
    {
      continue;
    }
    if (!actual || !actual->Has(key))
    {
      ReportLoss(owner + " metadata key lost", path, key->GetName());
    }
    else if (!IsSameValue(expected, actual, key))
    {
      ReportLoss(owner + " metadata key changed", path, key->GetName());
    }
  }
}

void CompareTrees(vtkDataObject* expected, vtkDataObject* actual, const std::string& path)
{
  if (Describe(expected) != Describe(actual))
  {
    ReportLoss(std::string(expected ? expected->GetClassName() : "null") + " came back as " +
        (actual ? actual->GetClassName() : "null"),
      path, Describe(expected) + " came back as " + Describe(actual));
    return;
  }
  if (!expected)
  {
    return;
  }
  CompareFieldData(expected, actual, path);

  if (auto expectedMB = vtkMultiBlockDataSet::SafeDownCast(expected))
  {
    auto actualMB = vtkMultiBlockDataSet::SafeDownCast(actual);
    if (expectedMB->GetNumberOfBlocks() != actualMB->GetNumberOfBlocks())
    {
      ReportLoss("number of blocks changed", path,
        vtk::to_string(expectedMB->GetNumberOfBlocks()) + " blocks came back as " +
          vtk::to_string(actualMB->GetNumberOfBlocks()));
      return;
    }
    for (unsigned int i = 0; i < expectedMB->GetNumberOfBlocks(); ++i)
    {
      const std::string childPath = path + "/" + vtk::to_string(i);
      if (expectedMB->HasMetaData(i))
      {
        vtkDataObject* block = expectedMB->GetBlock(i);
        CompareMetaData(expectedMB->GetMetaData(i),
          actualMB->HasMetaData(i) ? actualMB->GetMetaData(i) : nullptr,
          std::string("block (") + (block ? block->GetClassName() : "null") + ")", childPath);
      }
      CompareTrees(expectedMB->GetBlock(i), actualMB->GetBlock(i), childPath);
    }
  }
  else if (auto expectedMP = vtkMultiPieceDataSet::SafeDownCast(expected))
  {
    auto actualMP = vtkMultiPieceDataSet::SafeDownCast(actual);
    if (expectedMP->GetNumberOfPieces() != actualMP->GetNumberOfPieces())
    {
      ReportLoss("number of pieces changed", path,
        vtk::to_string(expectedMP->GetNumberOfPieces()) + " pieces came back as " +
          vtk::to_string(actualMP->GetNumberOfPieces()));
      return;
    }
    for (unsigned int i = 0; i < expectedMP->GetNumberOfPieces(); ++i)
    {
      const std::string piecePath = path + "/piece" + vtk::to_string(i);
      if (expectedMP->HasMetaData(i))
      {
        CompareMetaData(expectedMP->GetMetaData(i),
          actualMP->HasMetaData(i) ? actualMP->GetMetaData(i) : nullptr, "piece", piecePath);
      }
      CompareTrees(
        expectedMP->GetPieceAsDataObject(i), actualMP->GetPieceAsDataObject(i), piecePath);
    }
  }
}

// What a composite id of the multiblock stands for, and the entries of the
// collection its selector must pick.
struct CompositeIdInfo
{
  std::string Kind;
  std::string Description;
  std::set<unsigned int> Entries;
};

// Numbers the nodes the way vtkDataAssemblyUtilities::GenerateHierarchy does:
// depth first, every block and every piece gets a composite id, and every leaf,
// null block and vtkMultiPieceDataSet gets an entry of the collection.
void MapCompositeIds(vtkDataObject* dobj, std::vector<CompositeIdInfo>& infos,
  std::vector<unsigned int>& ancestors, unsigned int& nextEntry)
{
  const auto id = static_cast<unsigned int>(infos.size());
  infos.push_back({ dobj ? dobj->GetClassName() : "null block", Describe(dobj), {} });
  if (auto mb = vtkMultiBlockDataSet::SafeDownCast(dobj))
  {
    ancestors.push_back(id);
    for (unsigned int i = 0; i < mb->GetNumberOfBlocks(); ++i)
    {
      MapCompositeIds(mb->GetBlock(i), infos, ancestors, nextEntry);
    }
    ancestors.pop_back();
    return;
  }

  const unsigned int entry = nextEntry++;
  infos[id].Entries.insert(entry);
  for (unsigned int ancestor : ancestors)
  {
    infos[ancestor].Entries.insert(entry);
  }
  if (auto mp = vtkMultiPieceDataSet::SafeDownCast(dobj))
  {
    for (unsigned int i = 0; i < mp->GetNumberOfPieces(); ++i)
    {
      infos.push_back({ "piece", Describe(mp->GetPieceAsDataObject(i)), { entry } });
    }
  }
}

// ParaView stores the flat indices of vtkDataObjectTreeIterator, so the
// composite ids must be the same numbers.
void CompareWithFlatIndices(vtkMultiBlockDataSet* input, const std::vector<CompositeIdInfo>& infos)
{
  vtkSmartPointer<vtkDataObjectTreeIterator> iter;
  iter.TakeReference(input->NewTreeIterator());
  iter->VisitOnlyLeavesOff();
  iter->SkipEmptyNodesOff();
  for (iter->InitTraversal(); !iter->IsDoneWithTraversal(); iter->GoToNextItem())
  {
    const unsigned int flatIndex = iter->GetCurrentFlatIndex();
    const std::string actual = Describe(iter->GetCurrentDataObject());
    if (flatIndex >= infos.size() || infos[flatIndex].Description != actual)
    {
      ReportLoss("composite id differs from the flat index",
        "flat index " + vtk::to_string(flatIndex), actual);
    }
  }
}

std::string ToString(const std::set<unsigned int>& values)
{
  std::string result = "{";
  for (unsigned int value : values)
  {
    result += (result.size() > 1 ? ", " : "") + vtk::to_string(value);
  }
  return result + "}";
}

int NumberOfCompositeIds = 0;
int NumberOfPieceIds = 0;
int NumberOfSelectedEntries = 0;

void CompareSelectors(vtkMultiBlockDataSet* input)
{
  vtkNew<vtkDataAssembly> hierarchy;
  vtkNew<vtkPartitionedDataSetCollection> pdc;
  vtkDataAssemblyUtilities::GenerateHierarchy(input, hierarchy, pdc);

  std::vector<CompositeIdInfo> infos;
  std::vector<unsigned int> ancestors;
  unsigned int nextEntry = 0;
  MapCompositeIds(input, infos, ancestors, nextEntry);
  CompareWithFlatIndices(input, infos);

  vtkDataAssembly* assembly = pdc->GetDataAssembly();
  for (unsigned int id = 0; id < infos.size(); ++id)
  {
    const CompositeIdInfo& info = infos[id];
    const std::string path = "composite id " + vtk::to_string(id);
    ++NumberOfCompositeIds;
    NumberOfPieceIds += info.Kind == "piece" ? 1 : 0;
    const std::vector<std::string> selectors =
      vtkDataAssemblyUtilities::GetSelectorsForCompositeIds({ id }, hierarchy);
    if (selectors.empty())
    {
      ReportLoss("no selector for a " + info.Kind, path, info.Description);
      continue;
    }

    std::set<unsigned int> entries;
    for (int node : assembly->SelectNodes(selectors))
    {
      for (unsigned int entry : assembly->GetDataSetIndices(node, /*traverse_subtree=*/true))
      {
        entries.insert(entry);
      }
    }
    NumberOfSelectedEntries += static_cast<int>(entries.size());
    if (entries != info.Entries)
    {
      ReportLoss("selector of a " + info.Kind + " picks other entries", path,
        selectors.front() + " picks " + ToString(entries) + " instead of " +
          ToString(info.Entries));
    }

    const std::vector<unsigned int> ids =
      vtkDataAssemblyUtilities::GetSelectedCompositeIds(selectors, hierarchy);
    const std::set<unsigned int> idSet(ids.begin(), ids.end());
    if (info.Kind != "piece" && idSet.count(id) == 0)
    {
      ReportLoss("selector of a " + info.Kind + " maps back to other composite ids", path,
        selectors.front() + " maps back to " + ToString(idSet));
    }
  }
}

int NumberOfCases = 0;
int NumberOfFailedCases = 0;

void RunCase(const std::string& name, vtkMultiBlockDataSet* input)
{
  CurrentCase = name;
  NumberOfLossesInCase = 0;
  int numberOfEmptyEntries = 0;
  vtkSmartPointer<vtkMultiBlockDataSet> output = RoundTrip(input, numberOfEmptyEntries);
  const int numberOfEmptyMultiPieces = CountEmptyMultiPieces(input);
  if (numberOfEmptyEntries != numberOfEmptyMultiPieces)
  {
    ReportLoss("null block stored without a partition", "root",
      vtk::to_string(numberOfEmptyEntries) + " entries without partitions for " +
        vtk::to_string(numberOfEmptyMultiPieces) + " empty multipieces");
  }
  CompareTrees(input, output, "root");
  CompareSelectors(input);
  ++NumberOfCases;
  if (NumberOfLossesInCase > 0)
  {
    ++NumberOfFailedCases;
  }
}

void RunLeafCases()
{
  for (const char* type : LeafTypes)
  {
    for (int position = 0; position < 4; ++position)
    {
      for (bool withMetaData : { false, true })
      {
        auto root = PlaceLeaf(MakeLeaf(type), position, withMetaData);
        RunCase(std::string(type) + " as " + PositionNames[position] +
            (withMetaData ? " with metadata" : ""),
          root);
      }
    }
  }
}

vtkSmartPointer<vtkDataObject> MakeChild(int kind)
{
  switch (kind)
  {
    case 0:
      return MakeLeaf("vtkPolyData");
    case 1:
      return nullptr;
    case 2:
      return vtkSmartPointer<vtkMultiBlockDataSet>::New();
    case 3:
    {
      auto mb = vtkSmartPointer<vtkMultiBlockDataSet>::New();
      mb->SetBlock(0, MakeLeaf("vtkUnstructuredGrid"));
      return mb;
    }
    case 4:
      return vtkSmartPointer<vtkMultiPieceDataSet>::New();
    case 5:
    {
      auto mp = vtkSmartPointer<vtkMultiPieceDataSet>::New();
      mp->SetNumberOfPieces(2);
      return mp;
    }
    case 6:
    {
      auto mp = vtkSmartPointer<vtkMultiPieceDataSet>::New();
      mp->SetPiece(0, MakeLeaf("vtkImageData"));
      mp->SetPiece(2, MakeLeaf("vtkImageData"));
      return mp;
    }
    default:
    {
      vtkNew<vtkMultiBlockDataSet> inner;
      inner->SetBlock(0, MakeLeaf("vtkHyperTreeGrid"));
      auto outer = vtkSmartPointer<vtkMultiBlockDataSet>::New();
      outer->SetBlock(0, inner);
      return outer;
    }
  }
}

const std::array<const char*, 8> ChildKindNames = { "leaf", "null", "empty multiblock",
  "multiblock with a leaf", "empty multipiece", "multipiece of null pieces",
  "multipiece with leaves", "three-level chain" };

void RunSiblingPairCases()
{
  for (int first = 0; first < 8; ++first)
  {
    for (int second = 0; second < 8; ++second)
    {
      for (bool named : { false, true })
      {
        vtkNew<vtkMultiBlockDataSet> root;
        root->SetNumberOfBlocks(2);
        root->SetBlock(0, MakeChild(first));
        root->SetBlock(1, MakeChild(second));
        if (named)
        {
          SetName(root->GetMetaData(0u), "first");
          SetName(root->GetMetaData(1u), "second");
        }
        RunCase(std::string(ChildKindNames[first]) + " then " + ChildKindNames[second] +
            (named ? ", named" : ""),
          root);
      }
    }
  }
}

void RunEdgeCases()
{
  {
    vtkNew<vtkMultiBlockDataSet> root;
    RunCase("empty root", root);
  }
  {
    vtkNew<vtkMultiBlockDataSet> root;
    root->SetNumberOfBlocks(3);
    RunCase("root of null blocks", root);
  }
  {
    vtkNew<vtkMultiBlockDataSet> root;
    root->GetFieldData()->AddArray(MakeIntArray("root_field", 1));
    RunCase("empty root with field data", root);
  }
  {
    vtkNew<vtkMultiBlockDataSet> root;
    root->SetBlock(0, MakeLeaf("vtkPolyData"));
    root->SetBlock(1, MakeLeaf("vtkPolyData"));
    SetName(root->GetMetaData(0u), "same");
    SetName(root->GetMetaData(1u), "same");
    RunCase("duplicate sibling names", root);
  }
}

std::mt19937 Random(20261109);

int Pick(int n)
{
  return static_cast<int>(Random() % static_cast<unsigned int>(n));
}

const std::array<const char*, 6> RandomNames = { "a", "Block0", "with space", "x/y", "", "dup" };

void MaybeAddMetaData(vtkInformation* metadata)
{
  if (Pick(2) == 0)
  {
    SetName(metadata, RandomNames[Pick(static_cast<int>(RandomNames.size()))]);
  }
  if (Pick(4) == 0)
  {
    SetExtraKey(metadata);
  }
}

vtkSmartPointer<vtkMultiPieceDataSet> MakeRandomMultiPiece()
{
  auto mp = vtkSmartPointer<vtkMultiPieceDataSet>::New();
  const int numberOfPieces = Pick(4);
  mp->SetNumberOfPieces(numberOfPieces);
  for (int i = 0; i < numberOfPieces; ++i)
  {
    if (Pick(4) != 0)
    {
      mp->SetPiece(i, MakeLeaf(LeafTypes[Pick(static_cast<int>(LeafTypes.size()))]));
    }
    if (Pick(3) == 0)
    {
      MaybeAddMetaData(mp->GetMetaData(i));
    }
  }
  return mp;
}

// One array of each kind: integers, doubles with component names and
// information, the largest unsigned values, bits, strings with any byte, and
// variants.
void AddContainerFieldData(vtkFieldData* fieldData, int depth)
{
  fieldData->AddArray(MakeIntArray("container_field", depth));

  vtkNew<vtkDoubleArray> doubles;
  doubles->SetName("container doubles");
  doubles->SetNumberOfComponents(2);
  doubles->SetComponentName(1, "second component");
  doubles->InsertNextTuple2(0.1, -1e-300);
  doubles->InsertNextTuple2(1.0 / 3.0, 12345.678);
  doubles->GetInformation()->Set(vtkDataArray::UNITS_LABEL(), "m/s");
  vtkAbstractArray::DISCRETE_VALUES()->Append(doubles->GetInformation(), vtkVariant(0.1));
  fieldData->AddArray(doubles);

  vtkNew<vtkTypeUInt64Array> large;
  large->SetName("container_large");
  large->InsertNextValue(std::numeric_limits<vtkTypeUInt64>::max());
  fieldData->AddArray(large);

  vtkNew<vtkBitArray> bits;
  bits->SetName("container_bits");
  bits->InsertNextValue(1);
  bits->InsertNextValue(0);
  fieldData->AddArray(bits);

  vtkNew<vtkStringArray> strings;
  strings->SetName("container strings");
  strings->InsertNextValue("");
  strings->InsertNextValue("two words, 100%");
  strings->InsertNextValue(std::string("line\nbreak\0nul", 14));
  fieldData->AddArray(strings);

  vtkNew<vtkVariantArray> variants;
  variants->SetName("container_variants");
  variants->InsertNextValue(vtkVariant(static_cast<char>(65)));
  variants->InsertNextValue(vtkVariant("text"));
  variants->InsertNextValue(vtkVariant(2.5));
  variants->InsertNextValue(vtkVariant());
  fieldData->AddArray(variants);

  vtkNew<vtkIntArray> empty;
  empty->SetName("container_empty");
  fieldData->AddArray(empty);
}

vtkSmartPointer<vtkMultiBlockDataSet> MakeRandomMultiBlock(int depth)
{
  auto mb = vtkSmartPointer<vtkMultiBlockDataSet>::New();
  if (Pick(4) == 0)
  {
    AddContainerFieldData(mb->GetFieldData(), depth);
  }
  const int numberOfBlocks = Pick(5);
  mb->SetNumberOfBlocks(numberOfBlocks);
  for (int i = 0; i < numberOfBlocks; ++i)
  {
    const int kind = Pick(10);
    if (kind >= 1 && kind <= 4)
    {
      mb->SetBlock(i, MakeLeaf(LeafTypes[Pick(static_cast<int>(LeafTypes.size()))]));
    }
    else if (kind >= 5 && kind <= 6 && depth > 0)
    {
      mb->SetBlock(i, MakeRandomMultiBlock(depth - 1));
    }
    else if (kind >= 7 && kind <= 8)
    {
      auto mp = MakeRandomMultiPiece();
      if (Pick(4) == 0)
      {
        AddContainerFieldData(mp->GetFieldData(), depth);
      }
      mb->SetBlock(i, mp);
    }
    else if (kind == 9)
    {
      mb->SetBlock(i, vtkSmartPointer<vtkMultiBlockDataSet>::New());
    }
    // Otherwise the block stays null.
    MaybeAddMetaData(mb->GetMetaData(i));
  }
  return mb;
}

void RunRandomCases()
{
  for (int i = 0; i < 300; ++i)
  {
    auto root = MakeRandomMultiBlock(4);
    RunCase("random tree " + vtk::to_string(i), root);
  }
}

// Prints every loss and returns the number of categories.
int PrintSummary()
{
  std::cout << NumberOfFailedCases << " of " << NumberOfCases << " cases lost something.\n";
  std::cout << "In the PDCs: " << NumberOfEmptyEntries
            << " entries without partitions (empty multipieces), " << NumberOfNullPartitions
            << " null partitions (null blocks and pieces).\n";
  std::cout << "Checked the selectors of " << NumberOfCompositeIds << " composite ids ("
            << NumberOfPieceIds << " pieces), which picked " << NumberOfSelectedEntries
            << " entries in all.\n";
  for (const auto& loss : Losses)
  {
    std::cout << "\n" << loss.first << ": " << loss.second.Count << " times\n";
    std::cout << "  first: " << loss.second.FirstExample << "\n";
  }
  return static_cast<int>(Losses.size());
}
}

int TestMultiBlockRoundTrip(int, char*[])
{
  RunLeafCases();
  RunSiblingPairCases();
  RunEdgeCases();
  RunRandomCases();
  return PrintSummary() == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
