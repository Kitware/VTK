// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// VTK_DEPRECATED_IN_9_7_0
#define VTK_DEPRECATION_LEVEL 0

#include "vtkHDFReader.h"
#include "vtkAMRUtilities.h"
#include "vtkAffineArray.h"
#include "vtkCallbackCommand.h"
#include "vtkCellArray.h"
#include "vtkDataArray.h"
#include "vtkDataArraySelection.h"
#include "vtkDataAssembly.h"
#include "vtkDataObjectTree.h"
#include "vtkDataSet.h"
#include "vtkDataSetAttributes.h"
#include "vtkDoubleArray.h"
#include "vtkFileResourceStream.h"
#include "vtkHDFReaderImplementation.h"
#include "vtkHDFUtilities.h"
#include "vtkHDFVersion.h"
#include "vtkHyperTreeGrid.h"
#include "vtkImageData.h"
#include "vtkIndent.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkMatrix3x3.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkMultiPieceDataSet.h"
#include "vtkObjectFactory.h"
#include "vtkOverlappingAMR.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"
#include "vtkRectilinearGrid.h"
#include "vtkResourceStream.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkStringFormatter.h"
#include "vtkStructuredGrid.h"
#include "vtkTable.h"
#include "vtkUnstructuredGrid.h"

#include <vtksys/FStream.hxx>
#include <vtksys/SystemTools.hxx>

#include <algorithm>
#include <iostream>
#include <numeric>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkHDFReader);

namespace
{
//----------------------------------------------------------------------------
/**
 * Convenience tooling method that read from file or from the cache
 * It returns a std::pair containing a boolean and a smart pointer to the recovered data array.
 * If the cache was hit, the boolean is true, if not, it is false.
 */
template <typename ImplT, typename CacheT>
std::pair<bool, vtkSmartPointer<vtkDataArray>> ReadFromFileOrCache(ImplT* impl,
  std::shared_ptr<CacheT> cache, int tag, std::string name, std::string name_modifier,
  vtkIdType offset, vtkIdType size, bool mData = true)
{
  bool found = false;
  vtkSmartPointer<vtkDataArray> array;
  std::string cacheName = name + name_modifier;
  if (cache && cache->CheckExistsAndEqual(tag, cacheName, offset, size))
  {
    found = true;
    array = vtkDataArray::SafeDownCast(cache->Get(tag, cacheName));
    if (!array)
    {
      vtkErrorWithObjectMacro(nullptr, "Cannot read the " << cacheName << " array from cache");
      return std::make_pair(false, nullptr);
    }
  }
  else
  {
    array = vtk::TakeSmartPointer(mData ? impl->NewMetadataArray(name.c_str(), offset, size)
                                        : impl->NewArray(tag, name.c_str(), offset, size));
    if (!array)
    {
      vtkErrorWithObjectMacro(nullptr, "Cannot read the " + cacheName + " array from file");
      return std::make_pair(false, nullptr);
    }
    if (cache)
    {
      cache->Set(tag, cacheName, offset, size, array);
    }
  }
  return std::make_pair(found, array);
}

//----------------------------------------------------------------------------
template <typename T, typename CacheT>
bool ReadPolyDataPiece(T* impl, std::shared_ptr<CacheT> cache, vtkIdType pointOffset,
  vtkIdType numberOfPoints, std::vector<vtkIdType>& cellOffsets,
  std::vector<vtkIdType>& numberOfCells, std::vector<vtkIdType>& connectivityOffsets,
  std::vector<vtkIdType>& numberOfConnectivityIds, int filePiece, vtkPolyData* pieceData,
  const std::string& compositePath)
{
  auto readFromFileOrCache = [&](int tag, std::string name, vtkIdType offset, vtkIdType size)
  {
    std::string modifier = "_" + vtk::to_string(filePiece) + "_" + compositePath;
    return ReadFromFileOrCache(impl, cache, tag, name, modifier, offset, size);
  };

  auto [cachePoints, pointArray] = readFromFileOrCache(
    vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "Points", pointOffset, numberOfPoints);
  if (!pointArray)
  {
    vtkErrorWithObjectMacro(nullptr, "Cannot read the Points array");
    return false;
  }

  if (!cachePoints)
  {
    vtkNew<vtkPoints> pts;
    pts->SetData(pointArray);
    pieceData->SetPoints(pts);
  }

  for (std::size_t iTopo = 0; iTopo < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; ++iTopo)
  {
    const auto& name = vtkHDFUtilities::POLY_DATA_TOPOS[iTopo];
    auto [cacheOffset, offsetsArray] = readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG,
      (name + "/Offsets"), cellOffsets[iTopo], numberOfCells[iTopo] + 1);
    if (!offsetsArray)
    {
      vtkErrorWithObjectMacro(nullptr, "Cannot read the Offsets array for " + name);
      return false;
    }
    auto [cacheConnectivity, connectivityArray] =
      readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, (name + "/Connectivity"),
        connectivityOffsets[iTopo], numberOfConnectivityIds[iTopo]);
    if (!connectivityArray)
    {
      vtkErrorWithObjectMacro(nullptr, "Cannot read the Connectivity array for " + name);
      return false;
    }

    // Only call SetData if the data has changed
    // as it will change mTime on the cell arrays
    if (!cacheOffset || !cacheConnectivity)
    {
      vtkNew<vtkCellArray> cells;
      cells->SetData(offsetsArray, connectivityArray);
      switch (iTopo)
      {
        case (0):
          pieceData->SetVerts(cells);
          break;
        case (1):
          pieceData->SetLines(cells);
          break;
        case (2):
          pieceData->SetPolys(cells);
          break;
        case (3):
          pieceData->SetStrips(cells);
          break;
        default:
          break; // unreachable
      }
    }
  }
  return true;
}

}

//----------------------------------------------------------------------------
/*
 * A data cache for avoiding supplemental read of data that doesn't change from
 * one time step to the next
 */
struct vtkHDFReader::DataCache
{
  /*
   * The key is a pair of:
   * - first: an int flag referring to the attribute type
   * - second: a unique name associated to the array for that attribute type
   */
  using KeyT = std::pair<int, std::string>;
  /*
   * The values of the map are also pairs with:
   * - first: the extent of the last read array in the file
   * - second: a vtkSmartPointer to the array itself for quick access
   *
   * Technically the array pointer is already set on the data but it is easier to recover
   * it through the cache if ever needed
   */
  using ValueT = std::pair<std::vector<vtkIdType>, vtkSmartPointer<vtkAbstractArray>>;
  bool Has(int attribute, const std::string& key)
  {
    return (this->Map.find(KeyT{ attribute, key }) != this->Map.end());
  }

  template <typename T>
  bool CheckExistsAndEqual(int attribute, const std::string& name, const T& currentOffset)
  {
    if (!this->Has(attribute, name))
    {
      return false;
    }
    const auto& lastOffsets = this->Map.find(KeyT{ attribute, name })->second;
    if (lastOffsets.first.size() != currentOffset.size())
    {
      return false;
    }
    for (std::size_t iO = 0; iO < lastOffsets.first.size(); ++iO)
    {
      if (lastOffsets.first[iO] != static_cast<vtkIdType>(currentOffset[iO]))
      {
        return false;
      }
    }
    return true;
  }

  template <typename T, typename ArrayT>
  void Set(int attribute, const std::string& name, const T& offset, vtkSmartPointer<ArrayT> array)
  {
    auto key = KeyT{ attribute, name };
    this->Map.erase(key); // remove previous cache if any
    std::vector<vtkIdType> buff(offset.size());
    std::copy(offset.begin(), offset.end(), buff.begin());
    this->Map.emplace(
      key, ValueT{ std::move(buff), static_cast<vtkSmartPointer<vtkAbstractArray>>(array) });
  }

  template <typename OffT>
  bool CheckExistsAndEqual(
    int attribute, const std::string& name, const OffT& currentOffset, const OffT& currentSize)
  {
    std::vector<vtkIdType> buff{ static_cast<vtkIdType>(currentOffset),
      static_cast<vtkIdType>(currentSize) };
    return this->CheckExistsAndEqual(attribute, name, buff);
  }

  template <typename OffT, typename ArrayT>
  void Set(int attribute, const std::string& name, const OffT& offset, const OffT& size,
    vtkSmartPointer<ArrayT> array)
  {
    auto key = KeyT{ attribute, name };
    this->Map.erase(key); // remove previous cache if any
    std::vector<vtkIdType> buff{ static_cast<vtkIdType>(offset), static_cast<vtkIdType>(size) };
    this->Map.emplace(
      key, ValueT{ std::move(buff), static_cast<vtkSmartPointer<vtkAbstractArray>>(array) });
  }

  vtkSmartPointer<vtkAbstractArray> Get(int attribute, const std::string& name)
  {
    auto it = this->Map.find(KeyT{ attribute, name });
    if (it == this->Map.end())
    {
      return nullptr;
    }
    return it->second.second;
  }

private:
  std::map<KeyT, ValueT> Map;
};

//----------------------------------------------------------------------------
bool vtkHDFReader::ReadStructuredData(
  vtkDataSet* data, const std::vector<int>& wholeExtent, const std::vector<int>& localExtent)
{
  // in the same order as vtkDataObject::AttributeTypes: POINT, CELL
  for (int attributeType = 0; attributeType < vtkDataObject::FIELD; ++attributeType)
  {
    // For N cells, there are N+1 points
    const hsize_t pointModifier = (attributeType == vtkDataObject::POINT) ? 1 : 0;
    std::vector<std::string> names = this->Impl->GetArrayNames(attributeType);
    for (const std::string& name : names)
    {
      if (!this->DataArraySelection[attributeType]->ArrayIsEnabled(name.c_str()))
      {
        data->GetAttributesAsFieldData(attributeType)->RemoveArray(name.c_str());
        continue;
      }
      vtkSmartPointer<vtkDataArray> array;
      std::vector<hsize_t> fileExtent;

      vtkDebugMacro("Whole extent      " << name << " " << wholeExtent[0] << " " << wholeExtent[1]
                                         << " " << wholeExtent[2] << " " << wholeExtent[3] << " "
                                         << wholeExtent[4] << " " << wholeExtent[5]);
      vtkDebugMacro("Local extent      " << name << " " << localExtent[0] << " " << localExtent[1]
                                         << " " << localExtent[2] << " " << localExtent[3] << " "
                                         << localExtent[4] << " " << localExtent[5]);

      for (std::size_t iDim = 0; iDim < wholeExtent.size() / 2; ++iDim)
      {
        // Reverse axis order for VTK fortran order,
        // because VTK stores 2D/3D arrays in memory along columns (fortran order) rather
        // than along rows (C order)
        std::size_t rIDim = (wholeExtent.size() / 2) - 1 - iDim;

        if (wholeExtent[rIDim * 2] - wholeExtent[rIDim * 2 + 1] == 0)
        {
          // No extent in this dimension, this is one less dimension in the file
          continue;
        }

        fileExtent.push_back(localExtent[rIDim * 2] - wholeExtent[rIDim * 2]);
        fileExtent.push_back(localExtent[rIDim * 2 + 1] - wholeExtent[rIDim * 2]);

        // For a dimsension of size N, read N+1 point values
        fileExtent.back() += pointModifier;

        // Null dimensions have at least 1 value
        fileExtent.back() = std::max<size_t>(1, fileExtent.back());
      }

      if (this->GetHasTemporalData())
      {
        vtkIdType offset = this->Impl->GetArrayOffset(this->Step, attributeType, name);
        fileExtent.insert(fileExtent.begin(), offset >= 0 ? offset + 1 : this->Step + 1);
        fileExtent.insert(fileExtent.begin(), offset >= 0 ? offset : this->Step);
      }

      // Array names and extents may be identical in different composite leaves.
      const std::string cacheName = this->CompositeCachePath + "/" + name;
      bool cacheHit = false;
      // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
      if (this->UseCache && this->Cache->CheckExistsAndEqual(attributeType, cacheName, fileExtent))
      {
        array = vtkDataArray::SafeDownCast(this->Cache->Get(attributeType, cacheName));
        if (!array)
        {
          vtkErrorMacro("Error retrieving array " + name + " from cache.");
          return false;
        }
        cacheHit = true;
      }
      else
      {
        if ((array = vtk::TakeSmartPointer(
               this->Impl->NewArray(attributeType, name.c_str(), fileExtent))) == nullptr)
        {
          vtkErrorMacro("Error reading array " << name);
          return false;
        }
        array->SetName(name.c_str());
      }

      vtkDataSetAttributes* attributes = data->GetAttributes(attributeType);
      // Restore cached arrays removed by selections or replaced by a different extent.
      if (!cacheHit || attributes->GetAbstractArray(name.c_str()) != array)
      {
        this->Impl->AttachDatasetAttributeToArray(attributeType, array, attributes);
        attributes->AddArray(array);
      }

      // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
      if (!cacheHit && this->UseCache)
      {
        this->Cache->Set(attributeType, cacheName, fileExtent, array);
      }
    }
  }

  return true;
}

//----------------------------------------------------------------------------
vtkHDFReader::vtkHDFReader()
  : Cache(std::make_shared<DataCache>())
{
  this->FileName = nullptr;
  // Setup the selection callback to modify this object when an array
  // selection is changed.
  this->SelectionObserver = vtkCallbackCommand::New();
  this->SelectionObserver->SetCallback(&vtkHDFReader::SelectionModifiedCallback);
  this->SelectionObserver->SetClientData(this);
  for (const auto& attrType : vtkHDFUtilities::GetAttributeTypes())
  {
    this->DataArraySelection[attrType] = vtkDataArraySelection::New();
    this->DataArraySelection[attrType]->AddObserver(
      vtkCommand::ModifiedEvent, this->SelectionObserver);
  }
  this->SetNumberOfInputPorts(0);
  this->SetNumberOfOutputPorts(1);

  this->Impl = new vtkHDFReader::Implementation(this);
  this->TimeRange[0] = this->TimeRange[1] = 0.0;
}

//----------------------------------------------------------------------------
vtkHDFReader::~vtkHDFReader()
{
  delete this->Impl;
  this->SetFileName(nullptr);
  for (const auto& attrType : vtkHDFUtilities::GetAttributeTypes())
  {
    this->DataArraySelection[attrType]->RemoveObserver(this->SelectionObserver);
    this->DataArraySelection[attrType]->Delete();
  }
  this->SelectionObserver->Delete();
}

//----------------------------------------------------------------------------
void vtkHDFReader::SetFileName(const char* fileName)
{
  char* copy = nullptr;
  if (fileName)
  {
    copy = new char[std::strlen(fileName) + 1];
    std::strcpy(copy, fileName);
  }
  delete[] this->FileName;
  this->FileName = copy;
  this->InvalidateCache();
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkHDFReader::SetStream(vtkResourceStream* stream)
{
  this->Stream = stream;
  this->InvalidateCache();
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkHDFReader::InvalidateCache()
{
  this->Cache = std::make_shared<DataCache>();
  this->OutputCache = nullptr;
  this->CompositeCachePath.clear();
}

//------------------------------------------------------------------------------
vtkResourceStream* vtkHDFReader::GetStream()
{
  return this->Stream;
}

//----------------------------------------------------------------------------
void vtkHDFReader::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "FileName: " << (this->FileName ? this->FileName : "(none)") << "\n";
  os << indent << "CellDataArraySelection: " << this->DataArraySelection[vtkDataObject::CELL]
     << "\n";
  os << indent << "PointDataArraySelection: " << this->DataArraySelection[vtkDataObject::POINT]
     << "\n";
  os << indent << "FieldDataArraySelection: " << this->DataArraySelection[vtkDataObject::FIELD]
     << "\n";
  os << indent << "RowDataArraySelection: " << this->DataArraySelection[vtkDataObject::ROW] << "\n";
  os << indent << "HasTemporalData: " << (this->HasTemporalData ? "true" : "false") << "\n";
  os << indent << "NumberOfSteps: " << this->NumberOfSteps << "\n";
  os << indent << "Step: " << this->Step << "\n";
  os << indent << "TimeValue: " << this->TimeValue << "\n";
  os << indent << "TimeRange: " << this->TimeRange[0] << " - " << this->TimeRange[1] << "\n";
  if (this->Stream)
  {
    os << indent << "Stream: "
       << "\n";
    this->Stream->PrintSelf(os, indent.GetNextIndent());
  }
  else
  {
    os << indent << "Stream: (none)\n";
  }
}

//----------------------------------------------------------------------------
vtkDataSet* vtkHDFReader::GetOutputAsDataSet()
{
  return this->GetOutputAsDataSet(0);
}

//----------------------------------------------------------------------------
vtkDataSet* vtkHDFReader::GetOutputAsDataSet(int index)
{
  return vtkDataSet::SafeDownCast(this->GetOutputDataObject(index));
}

//----------------------------------------------------------------------------
bool vtkHDFReader::GetHasTemporalData()
{
  return this->HasTemporalData;
}

//----------------------------------------------------------------------------
void vtkHDFReader::SetHasTemporalData(bool hasTemporalData)
{
  this->HasTemporalData = hasTemporalData;
}

//----------------------------------------------------------------------------
// Major version should be incremented when older readers can no longer
// read files written for this reader. Minor versions are for added
// functionality that can be safely ignored by older readers.
int vtkHDFReader::CanReadFileVersion(int major, int vtkNotUsed(minor))
{
  return (major > vtkHDFMajorVersion) ? 0 : 1;
}

//------------------------------------------------------------------------------
vtkTypeBool vtkHDFReader::CanReadFile(const char* filename)
{
  vtkNew<vtkHDFReader> dummy;
  vtkHDFReader::Implementation impl(dummy);
  bool ret = impl.Open(filename, true);
  impl.Close();
  return ret;
}

//------------------------------------------------------------------------------
bool vtkHDFReader::CanReadFile(vtkResourceStream* stream)
{
  if (!stream)
  {
    return false;
  }

  stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
  vtkNew<vtkHDFReader> dummy;
  vtkHDFReader::Implementation impl(dummy);
  bool ret = impl.Open(stream, true);
  impl.Close();
  return ret;
}

//----------------------------------------------------------------------------
void vtkHDFReader::SelectionModifiedCallback(vtkObject*, unsigned long, void* clientdata, void*)
{
  static_cast<vtkHDFReader*>(clientdata)->Modified();
}

//----------------------------------------------------------------------------
int vtkHDFReader::GetNumberOfPointArrays()
{
  return this->DataArraySelection[vtkDataObject::POINT]->GetNumberOfArrays();
}

//----------------------------------------------------------------------------
const char* vtkHDFReader::GetPointArrayName(int index)
{
  return this->DataArraySelection[vtkDataObject::POINT]->GetArrayName(index);
}

//----------------------------------------------------------------------------
vtkDataArraySelection* vtkHDFReader::GetPointDataArraySelection()
{
  return this->DataArraySelection[vtkDataObject::POINT];
}

//----------------------------------------------------------------------------
vtkDataArraySelection* vtkHDFReader::GetFieldDataArraySelection()
{
  return this->DataArraySelection[vtkDataObject::FIELD];
}

//----------------------------------------------------------------------------
vtkDataArraySelection* vtkHDFReader::GetRowDataArraySelection()
{
  return this->DataArraySelection[vtkDataObject::ROW];
}

//----------------------------------------------------------------------------
int vtkHDFReader::GetNumberOfCellArrays()
{
  return this->DataArraySelection[vtkDataObject::CELL]->GetNumberOfArrays();
}

//----------------------------------------------------------------------------
vtkDataArraySelection* vtkHDFReader::GetCellDataArraySelection()
{
  return this->DataArraySelection[vtkDataObject::CELL];
}

//----------------------------------------------------------------------------
const char* vtkHDFReader::GetCellArrayName(int index)
{
  return this->DataArraySelection[vtkDataObject::CELL]->GetArrayName(index);
}

//------------------------------------------------------------------------------
int vtkHDFReader::RequestDataObject(vtkInformation*, vtkInformationVector** vtkNotUsed(inputVector),
  vtkInformationVector* outputVector)
{
  vtkInformation* info = outputVector->GetInformationObject(0);
  vtkDataObject* output = info->Get(vtkDataObject::DATA_OBJECT());

  if (!this->FileName && !this->Stream)
  {
    vtkErrorMacro("Requires valid input file name or stream");
    return 0;
  }

  if (this->Stream)
  {
    this->Stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
    if (!this->Impl->Open(this->Stream))
    {
      return 0;
    }
  }
  else if (!this->Impl->Open(this->FileName))
  {
    return 0;
  }

  auto version = this->Impl->GetVersion();
  if (!CanReadFileVersion(version[0], version[1]))
  {
    vtkWarningMacro("File version: " << version[0] << "." << version[1]
                                     << " is higher than "
                                        "this reader supports "
                                     << vtkHDFMajorVersion << "." << vtkHDFMinorVersion);
  }

  const int dataSetType = this->Impl->GetDataSetType();
  auto newOutput = this->Impl->GetNewDataSet(dataSetType);
  if (!newOutput)
  {
    this->Impl->Close();
    return 0;
  }
  if (!output || output->GetDataObjectType() != newOutput->GetDataObjectType())
  {
    this->Assembly = vtkSmartPointer<vtkDataAssembly>::New();
    info->Set(vtkDataObject::DATA_OBJECT(), newOutput);
    for (const auto& attrType : vtkHDFUtilities::GetAttributeTypes())
    {
      const std::vector<std::string> arrayNames = this->Impl->GetArrayNames(attrType);
      // Remove obsolete arrays from selection
      vtkIdType arrId = 0;
      while (arrId < this->DataArraySelection[attrType]->GetNumberOfArrays())
      {
        auto arrName = this->DataArraySelection[attrType]->GetArrayName(arrId);
        if (std::find(arrayNames.cbegin(), arrayNames.cend(), arrName) == arrayNames.cend())
        {
          // Selected array is not available anymore
          this->DataArraySelection[attrType]->RemoveArrayByName(arrName);
        }
        else
        {
          arrId++;
        }
      }
      // Add new arrays to selection
      for (const std::string& arrayName : arrayNames)
      {
        if (!this->DataArraySelection[attrType]->ArrayExists(arrayName.c_str()))
        {
          this->DataArraySelection[attrType]->AddArray(arrayName.c_str());
        }
      }
    }
  }

  this->Impl->Close();
  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::RequestInformation(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** vtkNotUsed(inputVector), vtkInformationVector* outputVector)
{
  if (!this->FileName && !this->Stream)
  {
    vtkErrorMacro("Requires valid input file name or stream");
    return 0;
  }
  // Ensures a new file is open. This happen for vtkFileSeriesReader
  // which does not call RequestDataObject for every time step.
  if (this->Stream)
  {
    this->Stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
    if (!this->Impl->Open(this->Stream))
    {
      vtkErrorMacro("Could not open stream");
      return 0;
    }
  }
  else if (!this->Impl->Open(this->FileName))
  {
    this->Impl->Close();
    vtkErrorMacro("Could not open file " << this->FileName);
    return 0;
  }

  vtkInformation* outInfo = outputVector->GetInformationObject(0);
  if (!outInfo)
  {
    this->Impl->Close();
    vtkErrorMacro("Invalid output information object");
    return 0;
  }

  bool res = this->SetupInformation(outInfo);
  this->Impl->Close();
  return res;
}

//------------------------------------------------------------------------------
int vtkHDFReader::SetupInformation(vtkInformation* outInfo)
{
  this->NumberOfSteps = this->Impl->GetNumberOfSteps();
  this->SetHasTemporalData(this->Impl->HasDataset("Steps"));

  int dataSetType = this->Impl->GetDataSetType();
  if (dataSetType == VTK_IMAGE_DATA)
  {
    int WholeExtent[6];
    double Origin[3];
    double Spacing[3];

    if (!this->Impl->GetImageAttributes(WholeExtent, Origin, Spacing))
    {
      return 0;
    }

    outInfo->Set(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), WholeExtent, 6);
    outInfo->Set(vtkDataObject::ORIGIN(), Origin, 3);
    outInfo->Set(vtkDataObject::SPACING(), Spacing, 3);
    outInfo->Set(CAN_PRODUCE_SUB_EXTENT(), 1);
  }
  else if (dataSetType == VTK_RECTILINEAR_GRID || dataSetType == VTK_STRUCTURED_GRID)
  {
    int Dimensions[3];
    if (!this->Impl->GetDimensionsAttribute(Dimensions))
    {
      return 0;
    }
    // Initialize WholeExtent based on Dimensions
    const int WholeExtent[6] = { 0, Dimensions[0] - 1, 0, Dimensions[1] - 1, 0, Dimensions[2] - 1 };
    outInfo->Set(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), WholeExtent, 6);
    outInfo->Set(CAN_PRODUCE_SUB_EXTENT(), 1);
  }
  else if (dataSetType == VTK_UNSTRUCTURED_GRID || dataSetType == VTK_POLY_DATA)
  {
    outInfo->Set(CAN_HANDLE_PIECE_REQUEST(), 1);
  }
  else if (dataSetType == VTK_TABLE)
  {
    outInfo->Set(CAN_HANDLE_PIECE_REQUEST(), 0);
  }
  else if (dataSetType == VTK_OVERLAPPING_AMR)
  {
    double Origin[3];
    if (!this->Impl->GetAttribute("Origin", 3, Origin))
    {
      vtkErrorMacro("Could not get Origin attribute");
      return 0;
    }
    outInfo->Set(vtkDataObject::ORIGIN(), Origin, 3);
    outInfo->Set(CAN_HANDLE_PIECE_REQUEST(), 1);
  }
  else if (dataSetType == VTK_HYPER_TREE_GRID)
  {
    outInfo->Set(CAN_HANDLE_PIECE_REQUEST(), 1);
  }
  else if (dataSetType == VTK_PARTITIONED_DATA_SET_COLLECTION ||
    dataSetType == VTK_MULTIBLOCK_DATA_SET)
  {
    outInfo->Set(CAN_HANDLE_PIECE_REQUEST(), 1);
    if (dataSetType == VTK_PARTITIONED_DATA_SET_COLLECTION)
    {
      this->GenerateAssembly();
    }
    if (!this->RetrieveDataArraysFromAssembly())
    {
      return 0;
    }
    if (!this->Impl->RetrieveHDFInformation(vtkHDFUtilities::VTKHDF_ROOT_PATH))
    {
      return 0;
    }
    if (!this->RetrieveStepsFromAssembly())
    {
      return 0;
    }
  }
  else
  {
    vtkErrorMacro("Invalid dataset type: " << dataSetType);
    return 0;
  }

  // Recover temporal data information
  if (this->GetHasTemporalData())
  {
    std::vector<double> values(this->NumberOfSteps, 0.0);
    {
      vtkSmartPointer<vtkDataArray> stepValues = vtk::TakeSmartPointer(this->Impl->GetStepValues());
      if (stepValues)
      {
        auto container = vtk::DataArrayValueRange<1>(stepValues);
        std::copy(container.begin(), container.end(), values.begin());

        this->TimeRange[0] = *std::min_element(values.begin(), values.end());
        this->TimeRange[1] = *std::max_element(values.begin(), values.end());
        outInfo->Set(vtkStreamingDemandDrivenPipeline::TIME_STEPS(), values.data(),
          static_cast<int>(values.size()));
        outInfo->Set(vtkStreamingDemandDrivenPipeline::TIME_RANGE(), this->TimeRange.data(), 2);
      }
    }
  }
  else
  {
    outInfo->Remove(vtkStreamingDemandDrivenPipeline::TIME_RANGE());
    outInfo->Remove(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
  }

  return 1;
}

//------------------------------------------------------------------------------
void vtkHDFReader::PrintPieceInformation(vtkInformation* outInfo)
{
  std::array<int, 6> updateExtent;
  outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT(), updateExtent.data());
  int numPieces = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES());
  int piece = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());
  int numGhosts = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_GHOST_LEVELS());

  std::cout << "Piece:" << piece << " " << numPieces << " " << numGhosts;
  if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT()))
  {
    std::cout << " Extent: " << updateExtent[0] << " " << updateExtent[1] << " " << updateExtent[2]
              << " " << updateExtent[3] << " " << updateExtent[4] << " " << updateExtent[5];
  }
  std::cout << std::endl;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkImageData* data)
{
  std::vector<int> wholeExtent(6);
  double Origin[3];
  double Spacing[3];

  if (!this->Impl->GetImageAttributes(wholeExtent.data(), Origin, Spacing))
  {
    return 0;
  }

  std::vector<int> updateExtent(wholeExtent.begin(), wholeExtent.end());
  if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT()))
  {
    outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT(), updateExtent.data());
  }

  data->SetOrigin(Origin);
  data->SetSpacing(Spacing);
  data->SetExtent(updateExtent.data());
  if (!this->Impl->GetAttribute("Direction", 9, data->GetDirectionMatrix()->GetData()))
  {
    return 0;
  }

  if (!ReadStructuredData(data, wholeExtent, updateExtent))
  {
    return 0;
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkRectilinearGrid* data)
{
  // Read dimensions
  int Dimensions[3];
  if (!this->Impl->GetDimensionsAttribute(Dimensions))
  {
    return 0;
  }
  data->SetDimensions(Dimensions);

  // Get whole extent and update extent
  std::vector<int> wholeExtent(6);
  data->GetExtent(wholeExtent.data());

  // Get update extent and set data extent accordingly
  std::vector<int> updateExtent(wholeExtent.begin(), wholeExtent.end());
  if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT()))
  {
    outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT(), updateExtent.data());
  }
  data->SetExtent(updateExtent.data());

  // Read temporal offsets if any
  vtkIdType XCoordsOffset =
    std::max<vtkIdType>(this->Impl->GetTemporalOffset(this->Step, "XCoordinatesOffsets"), 0);
  vtkIdType YCoordsOffset =
    std::max<vtkIdType>(this->Impl->GetTemporalOffset(this->Step, "YCoordinatesOffsets"), 0);
  vtkIdType ZCoordsOffset =
    std::max<vtkIdType>(this->Impl->GetTemporalOffset(this->Step, "ZCoordinatesOffsets"), 0);

  // Read X, Y, Z coordinates
  vtkSmartPointer<vtkDataArray> xCoords = vtk::TakeSmartPointer(this->Impl->NewMetadataArray(
    "XCoordinates", XCoordsOffset + updateExtent[0], updateExtent[1] - updateExtent[0] + 1));
  vtkSmartPointer<vtkDataArray> yCoords = vtk::TakeSmartPointer(this->Impl->NewMetadataArray(
    "YCoordinates", YCoordsOffset + updateExtent[2], updateExtent[3] - updateExtent[2] + 1));
  vtkSmartPointer<vtkDataArray> zCoords = vtk::TakeSmartPointer(this->Impl->NewMetadataArray(
    "ZCoordinates", ZCoordsOffset + updateExtent[4], updateExtent[5] - updateExtent[4] + 1));

  if (!xCoords || !yCoords || !zCoords)
  {
    vtkErrorMacro("Could not read coordinate arrays for RectilinearGrid");
    return 0;
  }

  data->SetXCoordinates(xCoords);
  data->SetYCoordinates(yCoords);
  data->SetZCoordinates(zCoords);

  // Read point and cell data
  if (!ReadStructuredData(data, wholeExtent, updateExtent))
  {
    return 0;
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkStructuredGrid* data)
{
  // Read dimensions
  int Dimensions[3];
  if (!this->Impl->GetDimensionsAttribute(Dimensions))
  {
    return 0;
  }
  data->SetDimensions(Dimensions);

  // Get whole extent and update extent
  std::vector<int> wholeExtent(6, 0);
  data->GetExtent(wholeExtent.data());

  // Get update extent and set data extent accordingly
  std::vector<int> localExtent(wholeExtent.begin(), wholeExtent.end());
  if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT()))
  {
    outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT(), localExtent.data());
  }
  data->SetExtent(localExtent.data());

  // Read Points array
  std::vector<hsize_t> fileExtent{ static_cast<hsize_t>(localExtent[4]),
    static_cast<hsize_t>(localExtent[5]) + 1, static_cast<hsize_t>(localExtent[2]),
    static_cast<hsize_t>(localExtent[3]) + 1, static_cast<hsize_t>(localExtent[0]),
    static_cast<hsize_t>(localExtent[1]) + 1, 0, 3 };

  // Coordinates for time steps are added to the first dimension
  vtkIdType offset = this->Impl->GetTemporalOffset(this->Step, "PointOffsets");
  if (offset >= 0)
  {
    fileExtent.insert(fileExtent.begin(), static_cast<hsize_t>(offset + 1));
    fileExtent.insert(fileExtent.begin(), static_cast<hsize_t>(offset));
  }

  vtkSmartPointer<vtkDataArray> points =
    vtk::TakeSmartPointer(this->Impl->NewMetadataArray("Points", fileExtent));
  points->SetNumberOfComponents(3);

  if (!points)
  {
    vtkErrorMacro("Could not read Points array for StructuredGrid");
    return 0;
  }

  vtkNew<vtkPoints> vtkpoints;
  vtkpoints->SetData(points);
  data->SetPoints(vtkpoints);

  // Read point and cell data
  if (!ReadStructuredData(data, wholeExtent, localExtent))
  {
    return 0;
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* vtkNotUsed(outInfo), vtkTable* data)
{
  // Read number of rows
  vtkIdType numberOfRows = this->Impl->GetMetadata("NumberOfRows", 1, this->Step)[0];
  data->SetNumberOfRows(numberOfRows);

  // Read row data
  int rowType = vtkDataObject::AttributeTypes::ROW;
  const std::vector<std::string> arrayNames = this->Impl->GetArrayNames(rowType);
  for (const std::string& name : arrayNames)
  {
    if (!this->DataArraySelection[rowType]->ArrayIsEnabled(name.c_str()))
    {
      continue;
    }

    vtkIdType arrayOffset = 0;
    if (this->GetHasTemporalData())
    {
      arrayOffset += this->Impl->GetArrayOffset(this->Step, rowType, name);
    }

    // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
    auto [cacheArray, array] =
      ::ReadFromFileOrCache(this->Impl, this->UseCache ? this->Cache : nullptr, rowType, name,
        this->CompositeCachePath, arrayOffset, numberOfRows, false);

    if (!array)
    {
      vtkErrorMacro("Error reading array " << name);
      return 0;
    }

    array->SetName(name.c_str());
    data->AddColumn(array);
    this->Impl->AttachDatasetAttributeToArray(rowType, array, data->GetRowData());
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::AddFieldArrays(vtkDataObject* data)
{
  const std::string nullPath;
  return this->ReadFieldArrays(data, nullPath);
}

//------------------------------------------------------------------------------
bool vtkHDFReader::ReadFieldArrays(vtkDataObject* data, const std::string& cachePath)
{
  if (!data)
  {
    return true;
  }

  const std::vector<std::string> names = this->Impl->GetArrayNames(vtkDataObject::FIELD);
  for (const std::string& name : names)
  {
    if (!this->DataArraySelection[vtkDataObject::FIELD]->ArrayIsEnabled(name.c_str()))
    {
      data->GetAttributesAsFieldData(vtkDataObject::FIELD)->RemoveArray(name.c_str());
      continue;
    }

    vtkSmartPointer<vtkAbstractArray> array;
    vtkIdType offset = -1;
    std::array<vtkIdType, 2> size = { -1, -1 };
    if (this->Impl->GetDataSetType() != VTK_OVERLAPPING_AMR && this->GetHasTemporalData())
    {
      size = this->Impl->GetFieldArraySize(this->Step, name);
      offset = this->Impl->GetArrayOffset(this->Step, vtkDataObject::FIELD, name);
      if (size[0] == 0 && size[1] == 0)
      {
        data->GetAttributesAsFieldData(vtkDataObject::FIELD)->RemoveArray(name.c_str());
        continue;
      }
    }

    const std::string cacheName = cachePath + "/" + name;
    bool cacheHit = false;
    // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
    if (this->UseCache &&
      this->Cache->CheckExistsAndEqual(vtkDataObject::FIELD, cacheName, offset, size[1]))
    {
      array = this->Cache->Get(vtkDataObject::FIELD, cacheName);
      if (!array)
      {
        vtkErrorMacro("Error retrieving array " + name + " from cache.");
        return false;
      }
      cacheHit = true;
    }
    else
    {
      if ((array = vtk::TakeSmartPointer(
             this->Impl->NewFieldArray(name.c_str(), offset, size[1], size[0]))) == nullptr)
      {
        vtkErrorMacro("Error reading array " << name);
        return false;
      }
      array->SetName(name.c_str());
      // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
      if (this->UseCache)
      {
        this->Cache->Set(vtkDataObject::FIELD, cacheName, offset, size[1], array);
      }
    }

    vtkFieldData* attributes = data->GetAttributesAsFieldData(vtkDataObject::FIELD);
    if (!cacheHit || attributes->GetAbstractArray(name.c_str()) != array)
    {
      attributes->AddArray(array);
    }
  }
  if (this->GetHasTemporalData())
  {
    vtkNew<vtkDoubleArray> time;
    time->SetName("Time");
    time->SetNumberOfComponents(1);
    time->SetNumberOfTuples(1);
    time->SetValue(0, this->TimeValue);
    data->GetAttributesAsFieldData(vtkDataObject::FIELD)->AddArray(time);
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFReader::ReadAMRData(vtkOverlappingAMR* data, unsigned int maxLevel,
  const std::map<int, vtkDataArraySelection*>& dataArraySelection, bool isTemporalData, int piece,
  int numberOfPieces)
{
  for (unsigned int level = 0; level < maxLevel; level++)
  {
    this->Impl->OpenGroupAsVTKGroup(vtkHDFUtilities::VTKHDF_ROOT_PATH); // Change root

    std::string levelGroupName = "Level" + vtk::to_string(level);
    if (!this->Impl->HasDataset(levelGroupName.c_str()))
    {
      vtkErrorMacro("Missing AMR level to read: " << level);
      return false;
    }

    std::string hdfPathName = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + levelGroupName;
    if (!this->Impl->RetrieveHDFInformation(
          vtkHDFUtilities::VTKHDF_ROOT_PATH, "/" + levelGroupName))
    {
      vtkErrorMacro("Could not retrieve AMR level information: " << level);
      return false;
    }
    this->Impl->OpenGroupAsVTKGroup(hdfPathName); // Change root

    for (int attributeType = vtkDataObject::AttributeTypes::POINT;
         attributeType <= vtkDataObject::AttributeTypes::CELL; ++attributeType)
    {
      const std::vector<std::string> arrayNames = this->Impl->GetArrayNames(attributeType);
      for (const std::string& name : arrayNames)
      {
        if (!dataArraySelection.at(attributeType)->ArrayIsEnabled(name.c_str()))
        {
          continue;
        }

        // Iterate over all datasets, read data and assign attribute
        hsize_t dataOffset = 0;
        hsize_t dataSize = 0;
        unsigned int numberOfDatasets = data->GetNumberOfBlocks(level);
        for (unsigned int dataSetIndex = 0; dataSetIndex < numberOfDatasets; ++dataSetIndex)
        {
          const vtkAMRBox& amrBox = data->GetAMRBox(level, dataSetIndex);

          // Here dataSize is the size of the previous dataset, read by this piece or not. Offset
          // is incremented, and a new size is specified after the increment.
          // This allows for reading AMR's where the size of the blocks vary
          // inside each level.
          dataOffset += dataSize;

          switch (attributeType)
          {
            case vtkDataObject::AttributeTypes::POINT:
              dataSize = amrBox.GetNumberOfNodes();
              break;
            case vtkDataObject::AttributeTypes::CELL:
              dataSize = amrBox.GetNumberOfCells();
              break;
          }

          // The blocks read by other pieces are skipped, after the offset has moved past them
          const int absoluteBlockIndex = data->GetAbsoluteBlockIndex(level, dataSetIndex);
          if (Implementation::GetAMRBlockPiece(absoluteBlockIndex, numberOfPieces) != piece)
          {
            continue;
          }

          vtkImageData* dataSet = data->GetDataSetAsImageData(level, dataSetIndex);
          if (dataSet == nullptr)
          {
            vtkErrorMacro(
              "Error fetching dataset at level " << level << " and dataSetIndex " << dataSetIndex);
            return false;
          }

          hsize_t offset = 0;
          if (isTemporalData)
          {
            if (!this->Impl->GetAMRTemporalOffsetForAttributeType(
                  level, attributeType, name, offset))
            {
              vtkErrorMacro("Error fetching temporal offset at level "
                << level << " for " << attributeType << " array named " << name);
              return false;
            }
          }

          // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
          auto [cacheArray, array] =
            ::ReadFromFileOrCache(this->Impl, this->UseCache ? this->Cache : nullptr, attributeType,
              name, "_" + levelGroupName, offset + dataOffset, dataSize, false);
          if (!array)
          {
            vtkErrorMacro("Error reading array " << name);
            return false;
          }

          // Static mesh is not implemented for AMR in the reader, so set array in all cases
          // see https://gitlab.kitware.com/vtk/vtk/-/work_items/20129
          array->SetName(name.c_str());
          vtkDataSetAttributes* attributes = dataSet->GetAttributes(attributeType);
          this->Impl->AttachDatasetAttributeToArray(attributeType, array, attributes);
          attributes->AddArray(array);
        }
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(const std::vector<vtkIdType>& numberOfPoints,
  const std::vector<vtkIdType>& numberOfCells,
  const std::vector<vtkIdType>& numberOfConnectivityIds,
  const std::vector<vtkIdType>& numberOfFaces,
  const std::vector<vtkIdType>& numberOfPolyhedronToFaceIds,
  const std::vector<vtkIdType>& numberOfFaceConnectivityIds,
  vtkHDFUtilities::TemporalGeometryOffsets& geoOffsets, int filePiece,
  vtkUnstructuredGrid* pieceData)
{
  auto readFromFileOrCache =
    [&](int tag, std::string name, vtkIdType offset, vtkIdType size, bool mData)
  {
    std::string modifier = "_" + vtk::to_string(filePiece) + "_" + this->CompositeCachePath;

    // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
    return ::ReadFromFileOrCache(
      this->Impl, this->UseCache ? this->Cache : nullptr, tag, name, modifier, offset, size, mData);
  };

  vtkIdType startingCellOffset = !geoOffsets.CellOffsets.empty() ? geoOffsets.CellOffsets[0] : 0;
  vtkIdType startingConnOffset =
    !geoOffsets.ConnectivityOffsets.empty() ? geoOffsets.ConnectivityOffsets[0] : 0;
  // read the piece and add it to data
  vtkIdType pointOffset =
    std::accumulate(numberOfPoints.data(), &numberOfPoints[filePiece], geoOffsets.PointOffset);
  auto [cachePoints, pointsArray] = readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG,
    "Points", pointOffset, numberOfPoints[filePiece], true);
  if (!pointsArray)
  {
    vtkErrorMacro("Cannot read the Points array");
    return 0;
  }

  if (!cachePoints)
  {
    vtkNew<vtkPoints> pts;
    pts->SetData(pointsArray);
    pieceData->SetPoints(pts);
  }

  vtkIdType cellReadOffset = std::accumulate(numberOfCells.data(), &numberOfCells[filePiece],
    startingCellOffset + geoOffsets.PartOffset + filePiece);

  // the offsets array has (numberOfCells[part] + 1) elements per part.
  auto [cacheOffsets, offsetsArray] = readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG,
    "Offsets", cellReadOffset, numberOfCells[filePiece] ? numberOfCells[filePiece] + 1 : 0, true);
  if (!offsetsArray)
  {
    vtkErrorMacro("Cannot read the Offsets array");
    return 0;
  }
  vtkIdType connectivityReadOffset = std::accumulate(
    numberOfConnectivityIds.data(), &numberOfConnectivityIds[filePiece], startingConnOffset);
  auto [cacheConnectivity, connectivityArray] =
    readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "Connectivity",
      connectivityReadOffset, numberOfConnectivityIds[filePiece], true);
  if (!connectivityArray)
  {
    vtkErrorMacro("Cannot read the Connectivity array");
    return 0;
  }
  vtkIdType cellOffset =
    std::accumulate(numberOfCells.data(), &numberOfCells[filePiece], startingCellOffset);
  auto [cacheTypes, typesArray] = readFromFileOrCache(
    vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "Types", cellOffset, numberOfCells[filePiece], true);
  if (!typesArray)
  {
    vtkErrorMacro("Cannot read the Types array");
    return 0;
  }
  vtkUnsignedCharArray* typesCharArray;
  if ((typesCharArray = vtkUnsignedCharArray::SafeDownCast(typesArray)) == nullptr)
  {
    vtkErrorMacro("Error: The Types array element is not unsigned char.");
    return 0;
  }

  vtkNew<vtkCellArray> cellArray;
  if (numberOfCells[filePiece] > 0)
  {
    // Don't set CellArray data when there are no cells to keep the dataset coherent
    cellArray->SetData(offsetsArray, connectivityArray);
  }

  // Process polyhedrons if any
  if (!numberOfFaces.empty() || !numberOfFaceConnectivityIds.empty() ||
    !numberOfPolyhedronToFaceIds.empty())
  {
    bool HasPolyhedronOffsets = this->Impl->HasDataset("PolyhedronOffsets");
    bool HasPolyhedronToFaces = this->Impl->HasDataset("PolyhedronToFaces");
    bool HasFaceOffsets = this->Impl->HasDataset("FaceOffsets");
    bool HasFaceConnectivity = this->Impl->HasDataset("FaceConnectivity");

    if (HasPolyhedronOffsets && HasPolyhedronToFaces && HasFaceOffsets && HasFaceConnectivity)
    {
      auto [cachePolyhedron, polyhedronOffsets] =
        readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "PolyhedronOffsets",
          cellReadOffset, numberOfCells[filePiece] ? numberOfCells[filePiece] + 1 : 0, true);
      if (!polyhedronOffsets)
      {
        vtkErrorMacro("Cannot read the PolyhedronOffsets array");
        return 0;
      }

      vtkIdType polyToFaceOffset = std::accumulate(numberOfPolyhedronToFaceIds.data(),
        &numberOfPolyhedronToFaceIds[filePiece], geoOffsets.PolyhedronToFaceIdOffset);

      auto [cacheToFaces, polyhedronToFaces] =
        readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "PolyhedronToFaces",
          polyToFaceOffset, numberOfPolyhedronToFaceIds[filePiece], true);
      if (!polyhedronToFaces)
      {
        vtkErrorMacro("Cannot read the PolyhedronToFaces array");
        return 0;
      }

      vtkIdType faceOffset = std::accumulate(numberOfFaces.data(), &numberOfFaces[filePiece],
        geoOffsets.FaceOffset + geoOffsets.PartOffset + filePiece);
      auto [cacheFace, faceOffsets] =
        readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "FaceOffsets", faceOffset,
          numberOfFaces[filePiece] ? numberOfFaces[filePiece] + 1 : 0, true);
      if (!faceOffsets)
      {
        vtkErrorMacro("Cannot read the FaceOffsets array");
        return 0;
      }

      vtkIdType faceConnectivityReadOffset = std::accumulate(numberOfFaceConnectivityIds.data(),
        &numberOfFaceConnectivityIds[filePiece], geoOffsets.FaceConnectivityOffset);
      auto [cacheFaceConnectivity, faceConnectivityArray] =
        readFromFileOrCache(vtkHDFUtilities::GEOMETRY_ATTRIBUTE_TAG, "FaceConnectivity",
          faceConnectivityReadOffset, numberOfFaceConnectivityIds[filePiece], true);
      if (!faceConnectivityArray)
      {
        vtkErrorMacro("Cannot read the FaceConnectivity array");
        return 0;
      }

      // Only update if cache was not fully hit
      if (!cacheOffsets || !cacheConnectivity || !cacheTypes || !cachePolyhedron || !cacheToFaces ||
        !cacheFace || !cacheFaceConnectivity)
      {
        vtkNew<vtkCellArray> faces;
        faces->SetData(faceOffsets, faceConnectivityArray);

        vtkNew<vtkCellArray> faceLocations;
        faceLocations->SetData(polyhedronOffsets, polyhedronToFaces);

        pieceData->SetPolyhedralCells(typesCharArray, cellArray, faceLocations, faces);
      }
    }
    else
    {
      vtkErrorMacro("Polyhedrons require 'PolyhedronOffsets', "
                    "'PolyhedronToFaces', 'FaceOffsets' and 'FaceConnectivity'.");
    }
  }
  else
  {
    // Only update if cache was not fully hit
    if (!cacheOffsets || !cacheConnectivity || !cacheTypes)
    {
      pieceData->SetCells(typesCharArray, cellArray);
    }
  }

  std::vector<vtkIdType> offsets = { pointOffset, cellOffset };
  std::vector<vtkIdType> startingOffsets = { geoOffsets.PointOffset, startingCellOffset };
  std::vector<const std::vector<vtkIdType>*> numberOf = { &numberOfPoints, &numberOfCells };

  for (int attributeType = vtkDataObject::AttributeTypes::POINT;
       attributeType <= vtkDataObject::AttributeTypes::CELL; ++attributeType)
  {
    const std::vector<std::string> names = this->Impl->GetArrayNames(attributeType);
    for (const std::string& name : names)
    {
      if (this->DataArraySelection[attributeType]->ArrayIsEnabled(name.c_str()))
      {
        vtkIdType arrayOffset = offsets[attributeType];
        if (this->GetHasTemporalData())
        {
          // Read offset for the array values is the temporal offset in "Steps/XDataOffsets/Array"
          // added to the number of X in previous parts of the time step.
          vtkIdType buff = this->Impl->GetArrayOffset(this->Step, attributeType, name);
          if (buff >= 0)
          {
            arrayOffset += buff - startingOffsets[attributeType];
          }
        }
        auto [cacheArray, array] = readFromFileOrCache(
          attributeType, name, arrayOffset, (*numberOf[attributeType])[filePiece], false);
        if (!array)
        {
          vtkErrorMacro("Cannot read the " << name << " array");
          return 0;
        }
        vtkDataSetAttributes* attributes = pieceData->GetAttributes(attributeType);
        // Restore cached arrays removed by the selection mechanism.
        if (!cacheArray || attributes->GetAbstractArray(name.c_str()) != array)
        {
          array->SetName(name.c_str());
          this->Impl->AttachDatasetAttributeToArray(attributeType, array, attributes);
          attributes->AddArray(array);
        }
      }
      else
      {
        pieceData->GetAttributesAsFieldData(attributeType)->RemoveArray(name.c_str());
      }
    }
  }
  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(
  vtkInformation* outInfo, vtkUnstructuredGrid* data, vtkPartitionedDataSet* pData)
{
  int numPartsInFile = this->Impl->GetNumberOfPieces();
  if (this->GetHasTemporalData())
  {
    numPartsInFile = this->Impl->GetNumberOfPieces(this->Step);
  }

  if (pData)
  {
    // Make sure there is the right number of partitions
    pData->SetNumberOfPartitions(numPartsInFile);
  }

  vtkHDFUtilities::TemporalGeometryOffsets geoOffs;

  if (this->GetHasTemporalData())
  {
    if (!geoOffs.GetOffsets(this->Impl, this->Step))
    {
      vtkErrorMacro("Error in reading temporal geometry offsets");
      return 0;
    }
  }

  std::vector<vtkIdType> numberOfPoints =
    this->Impl->GetMetadata("NumberOfPoints", numPartsInFile, geoOffs.PartOffset);
  if (numberOfPoints.empty())
  {
    return 0;
  }
  std::vector<vtkIdType> numberOfCells =
    this->Impl->GetMetadata("NumberOfCells", numPartsInFile, geoOffs.PartOffset);
  if (numberOfCells.empty())
  {
    return 0;
  }
  std::vector<vtkIdType> numberOfConnectivityIds =
    this->Impl->GetMetadata("NumberOfConnectivityIds", numPartsInFile, geoOffs.PartOffset);
  if (numberOfConnectivityIds.empty())
  {
    return 0;
  }

  bool HasNumFaceConn = this->Impl->HasDataset("NumberOfFaceConnectivityIds");
  bool HasNumFace = this->Impl->HasDataset("NumberOfFaces");
  bool HasNumPolyhToFace = this->Impl->HasDataset("NumberOfPolyhedronToFaceIds");
  std::vector<vtkIdType> numberOfFaceConnectivityIds, numberOfFaces, numberOfPolyhedronToFaceIds;

  if (HasNumFaceConn && HasNumFace && HasNumPolyhToFace)
  {
    numberOfFaceConnectivityIds =
      this->Impl->GetMetadata("NumberOfFaceConnectivityIds", numPartsInFile, geoOffs.PartOffset);
    if (numberOfFaceConnectivityIds.empty())
    {
      return 0;
    }
    numberOfFaces = this->Impl->GetMetadata("NumberOfFaces", numPartsInFile, geoOffs.PartOffset);
    if (numberOfFaces.empty())
    {
      return 0;
    }
    numberOfPolyhedronToFaceIds =
      this->Impl->GetMetadata("NumberOfPolyhedronToFaceIds", numPartsInFile, geoOffs.PartOffset);
    if (numberOfPolyhedronToFaceIds.empty())
    {
      return 0;
    }
  }
  else if (HasNumFaceConn || HasNumFace || HasNumPolyhToFace)
  {
    vtkErrorMacro("Polyhedrons require 'NumberOfFaceConnectivityIds', "
                  "'NumberOfFaces' and 'NumberOfPolyhedronToFaceIds'.");
    return 0;
  }

  int numPiecesPipeline = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES());
  int localPieceIdx = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());
  if (numPiecesPipeline == 0)
  {
    vtkErrorMacro("Number of pieces requested was set to 0");
    return 0;
  }

  std::vector<int> localPieceNums{ this->GetPieceAssignmentForDistribution(
    localPieceIdx, numPartsInFile, numPiecesPipeline) };

  // Set unread parts to null. Needed when changing piece distribution.
  for (int part = 0; part < numPartsInFile; part++)
  {
    if (pData && pData->GetPartition(part) &&
      std::find(localPieceNums.begin(), localPieceNums.end(), part) == localPieceNums.end())
    {
      pData->SetPartition(part, nullptr);
    }
  }
  for (const auto& filePiece : localPieceNums)
  {
    vtkUnstructuredGrid* pieceData = data;
    if (pData)
    {
      // If partitioned, recover the partition
      pieceData = vtkUnstructuredGrid::SafeDownCast(pData->GetPartition(filePiece));
    }
    if (!pieceData)
    {
      // if not created yet, create it
      vtkNew<vtkUnstructuredGrid> ug;
      pData->SetPartition(filePiece, ug);
      pieceData = ug.Get();
    }

    if (!this->Read(numberOfPoints, numberOfCells, numberOfConnectivityIds, numberOfFaces,
          numberOfPolyhedronToFaceIds, numberOfFaceConnectivityIds, geoOffs, filePiece, pieceData))
    {
      return 0;
    }
  }
  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkPolyData* data, vtkPartitionedDataSet* pData)
{
  // The number of pieces in this step
  int numPartsInFile = this->Impl->GetNumberOfPieces();
  if (this->GetHasTemporalData())
  {
    numPartsInFile = this->Impl->GetNumberOfPieces(this->Step);
  }

  if (pData)
  {
    // Make sure there is the right number of partitions
    pData->SetNumberOfPartitions(numPartsInFile);
  }

  // The initial offsetting with which to read the step in particular
  vtkIdType partOffset = 0;
  vtkIdType startingPointOffset = 0;
  std::vector<vtkIdType> startingCellOffsets(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
  std::vector<vtkIdType> startingConnectivityIdOffsets(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);

  if (this->GetHasTemporalData())
  {
    // Read the time offsets for this step
    vtkHDFUtilities::TemporalGeometryOffsets geoOffs;
    if (!geoOffs.GetOffsets(this->Impl, this->Step))
    {
      vtkErrorMacro("Error in reading temporal geometry offsets");
      return 0;
    }
    // bring these offsets up in scope
    partOffset = geoOffs.PartOffset;
    startingPointOffset = geoOffs.PointOffset;
    std::swap(startingCellOffsets, geoOffs.CellOffsets);
    std::swap(startingConnectivityIdOffsets, geoOffs.ConnectivityOffsets);
  }

  // extract the array containing the number of points for this step
  std::vector<vtkIdType> numberOfPoints =
    this->Impl->GetMetadata("NumberOfPoints", numPartsInFile, partOffset);
  if (numberOfPoints.empty())
  {
    vtkErrorMacro("Error in reading NumberOfPoints");
    return 0;
  }

  std::map<std::string, std::vector<vtkIdType>> numberOfCells;
  std::map<std::string, std::vector<vtkIdType>> numberOfConnectivityIds;
  for (const auto& name : vtkHDFUtilities::POLY_DATA_TOPOS)
  {
    // extract the array containing the number of cells of this topology for this step
    numberOfCells[name] =
      this->Impl->GetMetadata((name + "/NumberOfCells").c_str(), numPartsInFile, partOffset);
    if (numberOfCells[name].empty())
    {
      vtkErrorMacro("Error in reading NumberOfCells for " + name);
      return 0;
    }
    // extract the array containing the number of connectivity ids of this topology for this step
    numberOfConnectivityIds[name] = this->Impl->GetMetadata(
      (name + "/NumberOfConnectivityIds").c_str(), numPartsInFile, partOffset);
    if (numberOfConnectivityIds[name].empty())
    {
      vtkErrorMacro("Error in reading NumberOfConnectivityIds for " + name);
      return 0;
    }
  }
  // determine the stride to use when updating pieces
  int numPiecesPipeline = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES());
  // determine the initial piece number to update
  int localPieceIdx = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());

  if (numPiecesPipeline == 0)
  {
    vtkErrorMacro("Number of pieces requested was set to 0");
    return 0;
  }

  vtkIdType startingCellOffset =
    std::accumulate(startingCellOffsets.begin(), startingCellOffsets.end(), 0);
  std::vector<int> localPieceNums{ this->GetPieceAssignmentForDistribution(
    localPieceIdx, numPartsInFile, numPiecesPipeline) };

  // Set unread parts to null
  for (int part = 0; part < numPartsInFile; part++)
  {
    if (pData && pData->GetPartition(part) &&
      std::find(localPieceNums.begin(), localPieceNums.end(), part) == localPieceNums.end())
    {
      pData->SetPartition(part, nullptr);
    }
  }
  for (const auto& filePiece : localPieceNums)
  {
    // determine the exact offsetting for the piece that needs to be read
    vtkIdType pointOffset =
      std::accumulate(numberOfPoints.data(), &numberOfPoints[filePiece], startingPointOffset);
    std::vector<vtkIdType> cellOffsets(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
    std::vector<vtkIdType> pieceNumberOfCells(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
    std::vector<vtkIdType> connectivityOffsets(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
    std::vector<vtkIdType> pieceNumberOfConnectivityIds(vtkHDFUtilities::NUM_POLY_DATA_TOPOS, 0);
    for (std::size_t iTopo = 0; iTopo < vtkHDFUtilities::NUM_POLY_DATA_TOPOS; ++iTopo)
    {
      const auto& nCells = numberOfCells[vtkHDFUtilities::POLY_DATA_TOPOS[iTopo]];
      // Each stored partition contributes one extra offset, even with zero cells.
      cellOffsets[iTopo] = std::accumulate(nCells.begin(), nCells.begin() + filePiece,
        startingCellOffsets[iTopo] + partOffset + filePiece);
      pieceNumberOfCells[iTopo] = nCells[filePiece];
      const auto& nConnectivity = numberOfConnectivityIds[vtkHDFUtilities::POLY_DATA_TOPOS[iTopo]];
      connectivityOffsets[iTopo] = std::accumulate(nConnectivity.begin(),
        nConnectivity.begin() + filePiece, startingConnectivityIdOffsets[iTopo]);
      pieceNumberOfConnectivityIds[iTopo] = nConnectivity[filePiece];
    }

    vtkPolyData* pieceData = data;
    if (pData)
    {
      // If partitioned, recover the partition
      pieceData = vtkPolyData::SafeDownCast(pData->GetPartition(filePiece));
    }
    if (!pieceData)
    {
      // if not created yet, create it
      vtkNew<vtkPolyData> pd;
      pData->SetPartition(filePiece, pd);
      pieceData = pd.Get();
    }

    // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
    // populate the poly data piece
    if (!::ReadPolyDataPiece(this->Impl, this->UseCache ? this->Cache : nullptr, pointOffset,
          numberOfPoints[filePiece], cellOffsets, pieceNumberOfCells, connectivityOffsets,
          pieceNumberOfConnectivityIds, filePiece, pieceData, this->CompositeCachePath))
    {
      vtkErrorMacro(
        "There was an error in reading the " << filePiece << " piece of the poly data file.");
      return 0;
    }

    // sum over topologies to get total offsets for fields
    vtkIdType cellOffset = startingCellOffset;
    for (const auto& name : vtkHDFUtilities::POLY_DATA_TOPOS)
    {
      const auto& nCells = numberOfCells[name];
      cellOffset = std::accumulate(nCells.begin(), nCells.begin() + filePiece, cellOffset);
    }
    vtkIdType accumulatedNumberOfCells =
      std::accumulate(pieceNumberOfCells.begin(), pieceNumberOfCells.end(), 0);

    // read point and cell data arrays
    std::vector<vtkIdType> offsets = { pointOffset, cellOffset };
    std::vector<vtkIdType> startingOffsets = { startingPointOffset, startingCellOffset };
    std::vector<vtkIdType> numberOf = { numberOfPoints[filePiece], accumulatedNumberOfCells };
    for (int attributeType = vtkDataObject::AttributeTypes::POINT;
         attributeType <= vtkDataObject::AttributeTypes::CELL; ++attributeType)
    {
      const std::vector<std::string> names = this->Impl->GetArrayNames(attributeType);
      for (const std::string& name : names)
      {
        if (this->DataArraySelection[attributeType]->ArrayIsEnabled(name.c_str()))
        {
          vtkIdType arrayOffset = offsets[attributeType];
          if (this->GetHasTemporalData())
          {
            vtkIdType buff = this->Impl->GetArrayOffset(this->Step, attributeType, name);
            if (buff >= 0)
            {
              arrayOffset += buff - startingOffsets[attributeType];
            }
          }
          // VTK_DEPRECATED_IN_9_7_0 Remove this->UseCache
          auto [cacheArray, array] =
            ::ReadFromFileOrCache(this->Impl, this->UseCache ? this->Cache : nullptr, attributeType,
              name, "_" + vtk::to_string(filePiece) + this->CompositeCachePath, arrayOffset,
              numberOf[attributeType], false);
          if (!array)
          {
            vtkErrorMacro("Error reading array " << name);
            return 0;
          }
          vtkDataSetAttributes* attributes = pieceData->GetAttributes(attributeType);
          // Restore cached arrays removed by the selection mechanism.
          if (!cacheArray || attributes->GetAbstractArray(name.c_str()) != array)
          {
            array->SetName(name.c_str());
            this->Impl->AttachDatasetAttributeToArray(attributeType, array, attributes);
            attributes->AddArray(array);
          }
        }
        else
        {
          pieceData->GetAttributesAsFieldData(attributeType)->RemoveArray(name.c_str());
        }
      }
    }
  }
  return 1;
}

//------------------------------------------------------------------------------
std::vector<int> vtkHDFReader::GetPieceAssignmentForDistribution(
  int pieceIdx, int numDatasets, int numPieces) const
{
  int div = numDatasets / numPieces;
  int mod = numDatasets % numPieces;

  // Given 7 datasets and 4 pieces, 7%4=3, idx 0,1,2 get 2 pieces, and idx 3 gets 1
  int localNumPieces = div;
  if (pieceIdx < mod && mod > 0)
  {
    localNumPieces++;
  }
  std::vector<int> localPiecesIds(localNumPieces);
  if (this->PieceDistribution == Interleave)
  {
    for (int id = 0; id < localNumPieces; id++)
    {
      localPiecesIds[id] = pieceIdx + id * numPieces;
    }
  }
  else
  {
    int localOffset = pieceIdx * div;
    if (mod > 0)
    {
      localOffset += std::min(mod, pieceIdx);
    }
    std::iota(localPiecesIds.begin(), localPiecesIds.end(), localOffset);
  }

  return localPiecesIds;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkPartitionedDataSetCollection* pdc)
{
  this->Impl->OpenGroupAsVTKGroup("VTKHDF/");
  // Save temporal information, that can be overridden when changing root dataset
  bool isPDCTemporal = this->GetHasTemporalData();
  vtkIdType pdcSteps = this->NumberOfSteps;

  const std::vector<std::string> datasets =
    this->Impl->GetOrderedChildrenOfGroup(vtkHDFUtilities::VTKHDF_ROOT_PATH);

  pdc->SetNumberOfPartitionedDataSets(
    static_cast<unsigned int>(datasets.size() - 1)); // One child is the assembly
  pdc->SetDataAssembly(this->Assembly);
  for (const auto& datasetName : datasets)
  {
    if (datasetName == "Assembly")
    {
      continue;
    }
    std::string hdfPathName = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + datasetName;
    if (!this->Impl->HasAttribute(hdfPathName.c_str(), "Type"))
    {
      // Empty partition, ignore
      continue;
    }
    if (!this->Impl->RetrieveHDFInformation(hdfPathName))
    {
      return 0;
    }
    this->Impl->OpenGroupAsVTKGroup(hdfPathName); // Change root

    int dsIndex = -1;
    this->Impl->GetAttribute("Index", 1, &dsIndex);
    if (dsIndex == -1)
    {
      vtkErrorMacro("Could not get 'Index' attribute for dataset " << hdfPathName);
      return 0;
    }

    const int numPieces = this->Impl->GetNumberOfPieces(this->Step);
    const int datatype = this->Impl->GetDataSetType();

    this->CompositeCachePath = datasetName;

    vtkDataObject* dataObject = nullptr;
    vtkPartitionedDataSet* pds = pdc->GetPartitionedDataSet(dsIndex);

    // Optional "Name" attribute to support duplicate top-level block names
    std::string originalName = datasetName;
    if (this->Impl->HasAttribute(hdfPathName.c_str(), "Name") &&
      !this->Impl->GetStringAttribute("Name", originalName))
    {
      vtkErrorMacro("Could not read 'Name' attribute for dataset " << hdfPathName);
      return 0;
    }
    pdc->GetMetaData(dsIndex)->Set(vtkCompositeDataSet::NAME(), originalName);

    // Use partitions if already available
    int piece = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());
    if (pds && pds->GetPartition(piece))
    {
      if (numPieces > 1)
      {
        dataObject = pds;
      }
      else
      {
        dataObject = pds->GetPartition(piece);
      }
    }
    else
    {
      // Create data when not available
      vtkSmartPointer<vtkDataObject> newDataObject = this->Impl->GetNewDataSet(datatype);
      dataObject = newDataObject;
      pds = vtkPartitionedDataSet::SafeDownCast(dataObject);
      if (pds)
      {
        pdc->SetPartitionedDataSet(dsIndex, pds);
      }
      else
      {
        // Craft a PDS from the single-part data object received
        vtkNew<vtkPartitionedDataSet> newPDS;
        newPDS->SetNumberOfPartitions(1);
        newPDS->SetPartition(0, dataObject);
        pdc->SetPartitionedDataSet(dsIndex, newPDS);
        pds = newPDS;
      }
    }

    if (!this->ReadData(outInfo, dataObject))
    {
      return 0;
    }

    for (unsigned int idx = 0; idx < pds->GetNumberOfPartitions(); ++idx)
    {
      if (!this->ReadFieldArrays(pds->GetPartitionAsDataObject(idx), datasetName))
      {
        return 0;
      }
    }
  }

  // Implementation can point to a subset due to the previous method instead of the root, reset it
  // to avoid any conflict for temporal dataset.
  this->Impl->RetrieveHDFInformation(vtkHDFUtilities::VTKHDF_ROOT_PATH);
  this->SetHasTemporalData(isPDCTemporal);
  this->NumberOfSteps = pdcSteps;

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkMultiBlockDataSet* mb)
{
  // Save temporal information, that can be overridden when changing root dataset
  bool isPDCTemporal = this->GetHasTemporalData();
  vtkIdType pdcSteps = this->NumberOfSteps;

  int result = this->ReadRecursively(outInfo, mb, vtkHDFUtilities::VTKHDF_ROOT_PATH + "/Assembly");

  if (!this->Impl->RetrieveHDFInformation(vtkHDFUtilities::VTKHDF_ROOT_PATH))
  {
    return 0;
  }
  this->SetHasTemporalData(isPDCTemporal);
  this->NumberOfSteps = pdcSteps;

  return result;
}

//------------------------------------------------------------------------------
void vtkHDFReader::GenerateAssembly()
{
  this->Assembly->Initialize();
  this->Impl->FillAssembly(this->Assembly);
}

//------------------------------------------------------------------------------
bool vtkHDFReader::RetrieveStepsFromAssembly()
{
  const std::vector<std::string> datasets =
    this->Impl->GetOrderedChildrenOfGroup(vtkHDFUtilities::VTKHDF_ROOT_PATH);
  for (const auto& datasetName : datasets)
  {
    if (datasetName == "Assembly")
    {
      continue;
    }
    std::string hdfPathName = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + datasetName;
    if (!this->Impl->HasAttribute(hdfPathName.c_str(), "Type"))
    {
      // Do not read the (null) block if type is not set
      continue;
    }
    this->Impl->OpenGroupAsVTKGroup(hdfPathName);
    std::size_t nStep = this->Impl->GetNumberOfSteps();

    if (this->Impl->HasDataset("Steps"))
    {
      if (this->GetHasTemporalData() && this->NumberOfSteps != static_cast<vtkIdType>(nStep))
      {
        vtkErrorMacro("This composite file has mismatching number of steps between datasets : "
          << this->NumberOfSteps << " and " << nStep
          << ". Number of steps need to be the same across composite components.");
        return false;
      }
      this->NumberOfSteps = nStep;
      this->SetHasTemporalData(true);
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkHDFReader::RetrieveDataArraysFromAssembly()
{
  const std::vector<std::string> datasets =
    this->Impl->GetOrderedChildrenOfGroup(vtkHDFUtilities::VTKHDF_ROOT_PATH);
  for (const auto& datasetName : datasets)
  {
    if (datasetName == "Assembly")
    {
      continue;
    }
    std::string hdfPathName = vtkHDFUtilities::VTKHDF_ROOT_PATH + "/" + datasetName;

    if (!this->Impl->HasAttribute(hdfPathName.c_str(), "Type"))
    {
      continue; // Allow empty datasets in assembly
    }
    if (!this->Impl->RetrieveHDFInformation(hdfPathName))
    {
      return false;
    }

    for (const auto& attrType : vtkHDFUtilities::GetAttributeTypes())
    {
      const std::vector<std::string> arrayNames = this->Impl->GetArrayNames(attrType);
      for (const std::string& arrayName : arrayNames)
      {
        this->DataArraySelection[attrType]->AddArray(arrayName.c_str());
      }
    }
  }

  return true;
}

//------------------------------------------------------------------------------
int vtkHDFReader::ReadRecursively(
  vtkInformation* outInfo, vtkMultiBlockDataSet* dataMB, const std::string& path)
{
  this->Impl->OpenGroupAsVTKGroup(path);

  const std::vector<std::string> datasets = this->Impl->GetOrderedChildrenOfGroup(path);
  dataMB->SetNumberOfBlocks(static_cast<unsigned int>(datasets.size()));
  for (int i = 0; i < static_cast<int>(datasets.size()); i++)
  {
    const std::string& nodeName = datasets.at(i);
    const std::string hdfPath = path + "/" + nodeName;

    if (!this->Impl->OpenGroupAsVTKGroup(hdfPath))
    {
      return 0;
    }

    std::string originalName = nodeName;
    if (this->Impl->HasAttribute(hdfPath.c_str(), "Name") &&
      !this->Impl->GetStringAttribute("Name", originalName))
    {
      vtkErrorMacro("Could not read 'Name' attribute for block " << hdfPath);
      return 0;
    }
    dataMB->GetMetaData(i)->Set(vtkCompositeDataSet::NAME(), originalName);
    if (this->Impl->IsPathSoftLink(hdfPath))
    {
      if (!this->Impl->HasAttribute(hdfPath.c_str(), "Type"))
      {
        dataMB->SetBlock(i, nullptr);
        continue;
      }
      if (!this->Impl->RetrieveHDFInformation(hdfPath))
      {
        return 0;
      }
      this->Impl->OpenGroupAsVTKGroup(hdfPath); // Set current path as HDF5 root

      const int datatype = this->Impl->GetDataSetType();

      this->CompositeCachePath = hdfPath;

      vtkDataObject* dataObject = dataMB->GetBlock(i);
      vtkSmartPointer<vtkDataObject> newDataObject;
      if (!dataObject)
      {
        // Create data if it is not yet available
        newDataObject = this->Impl->GetNewDataSet(datatype);
        if (vtkPartitionedDataSet::SafeDownCast(newDataObject))
        {
          newDataObject.TakeReference(vtkMultiPieceDataSet::New());
        }
        dataObject = newDataObject;
        dataMB->SetBlock(i, dataObject);
      }
      if (!this->ReadData(outInfo, dataObject))
      {
        return 0;
      }

      if (!this->ReadFieldArrays(dataMB->GetBlock(i), hdfPath))
      {
        return 0;
      }
    }
    else
    {
      // Node is not a leaf, recurse
      vtkMultiBlockDataSet* childGroup = vtkMultiBlockDataSet::SafeDownCast(dataMB->GetBlock(i));
      vtkSmartPointer<vtkMultiBlockDataSet> newChildGroup;
      if (!childGroup)
      {
        // Create node if not available yet
        newChildGroup = vtkSmartPointer<vtkMultiBlockDataSet>::New();
        childGroup = newChildGroup;
        dataMB->SetBlock(i, childGroup);
      }
      if (!this->ReadRecursively(outInfo, childGroup, hdfPath))
      {
        return 0;
      }
    }
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(vtkInformation* outInfo, vtkOverlappingAMR* data)
{
  int piece = 0;
  int numberOfPieces = 1;
  if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER()) &&
    outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES()))
  {
    piece = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());
    numberOfPieces = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES());
  }

  double Origin[3];
  if (!this->Impl->GetAttribute("Origin", 3, Origin))
  {
    vtkErrorMacro("Could not get Origin attribute");
    return 0;
  }
  data->SetOrigin(Origin);

  // Get the number of levels
  unsigned int maxLevel = this->Impl->GetAMRNumberOfLevels();

  // Construct offsets and metadata
  if (this->GetHasTemporalData())
  {
    if (!this->Impl->ComputeAMROffsetsPerLevels(this->DataArraySelection, this->Step, maxLevel))
    {
      return 0;
    }
  }
  else
  {
    if (!this->Impl->ComputeAMRBlocksPerLevels(maxLevel))
    {
      return 0;
    }
  }

  if (this->MaximumLevelsToReadByDefaultForAMR > 0 &&
    this->MaximumLevelsToReadByDefaultForAMR < maxLevel)
  {
    maxLevel = this->MaximumLevelsToReadByDefaultForAMR;
  }

  // Read AMR topology
  if (!this->Impl->ReadAMRTopology(
        data, maxLevel, Origin, this->GetHasTemporalData(), piece, numberOfPieces))
  {
    return 1;
  }

  // Read the actual AMR data
  if (!this->ReadAMRData(data, maxLevel, this->DataArraySelection, this->GetHasTemporalData(),
        piece, numberOfPieces))
  {
    return 1;
  }

  // Every block is read by some piece, so the blanking of a local block can use the boxes of the
  // children that other pieces hold
  std::vector<int> processMap(data->GetNumberOfBlocks());
  for (unsigned int block = 0; block < processMap.size(); ++block)
  {
    processMap[block] = Implementation::GetAMRBlockPiece(block, numberOfPieces);
  }
  vtkAMRUtilities::BlankCells(data, processMap);

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(
  vtkInformation* outInfo, vtkHyperTreeGrid* data, vtkPartitionedDataSet* pData)
{
  int filePieceCount = this->Impl->GetNumberOfPieces();
  if (this->GetHasTemporalData())
  {
    filePieceCount = this->Impl->GetNumberOfPieces(this->Step);
  }

  if (pData)
  {
    // Make sure there is the right number of partitions
    pData->SetNumberOfPartitions(filePieceCount);
  }

  vtkIdType step = this->GetHasTemporalData() ? this->Step : -1;
  vtkHDFUtilities::TemporalHyperTreeGridOffsets htgTemporalOffsets(this->Impl, step);
  if (!htgTemporalOffsets.Success)
  {
    vtkErrorMacro("Error in reading temporal hyper tree grid offsets");
    return 0;
  }

  // Read NumberOfTrees, Cells and Depths
  std::vector<vtkIdType> numberOfTrees =
    this->Impl->GetMetadata("NumberOfTrees", filePieceCount, htgTemporalOffsets.PartOffset);
  if (numberOfTrees.empty())
  {
    return 0;
  }
  std::vector<vtkIdType> numberOfCells =
    this->Impl->GetMetadata("NumberOfCells", filePieceCount, htgTemporalOffsets.PartOffset);
  if (numberOfCells.empty())
  {
    return 0;
  }
  std::vector<vtkIdType> numberOfDepths =
    this->Impl->GetMetadata("NumberOfDepths", filePieceCount, htgTemporalOffsets.PartOffset);
  if (numberOfDepths.empty())
  {
    return 0;
  }
  std::vector<vtkIdType> descriptorSizes =
    this->Impl->GetMetadata("DescriptorsSize", filePieceCount, htgTemporalOffsets.PartOffset);
  if (numberOfDepths.empty())
  {
    return 0;
  }

  int memoryPieceCount = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_PIECES());
  int piece = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_PIECE_NUMBER());
  if (memoryPieceCount == 0)
  {
    vtkErrorMacro("Number of pieces per process was set to 0");
    return 0;
  }

  for (int filePiece = piece; filePiece < filePieceCount; filePiece += memoryPieceCount)
  {
    vtkHyperTreeGrid* pieceData = data;
    if (pData)
    {
      // If partitioned, recover the partition
      pieceData = vtkHyperTreeGrid::SafeDownCast(pData->GetPartition(filePiece));
    }
    if (!pieceData)
    {
      // if not created yet, create it
      vtkNew<vtkHyperTreeGrid> htg;
      htg->Initialize();
      pData->SetPartition(filePiece, htg);
      pieceData = htg.Get();
    }

    if (!this->Read(numberOfTrees, numberOfCells, numberOfDepths, descriptorSizes,
          htgTemporalOffsets, filePiece, pieceData))
    {
      return 0;
    }
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::Read(const std::vector<vtkIdType>& numberOfTrees,
  const std::vector<vtkIdType>& numberOfCells, const std::vector<vtkIdType>& numberOfDepths,
  const std::vector<vtkIdType>& descriptorSizes,
  const vtkHDFUtilities::TemporalHyperTreeGridOffsets& htgTemporalOffsets, int filePiece,
  vtkHyperTreeGrid* pieceData)
{
  // Offsets are in bytes but sizes are in bits. New pieces always start
  auto sumByteSizes = [](vtkIdType startOffsetInBytes, vtkIdType addedBits)
  {
    return startOffsetInBytes + ((addedBits + 8 - 1) / 8); // Integer 'ceil'
  };

  // Get read offsets for the piece we are reading for the current time step
  // Add the offset for the time step to the number of cells/trees/etc. in previous partitions of
  // the current time step
  const vtkIdType cellOffset = std::accumulate(numberOfCells.data(), &numberOfCells[filePiece], 0);
  const vtkIdType treeIdsOffset = std::accumulate(
    numberOfTrees.data(), &numberOfTrees[filePiece], htgTemporalOffsets.TreeIdsOffset);
  const vtkIdType verticesPerDepthOffset = std::accumulate(numberOfDepths.data(),
    &numberOfDepths[filePiece], htgTemporalOffsets.NumberOfCellsPerTreeDepthOffset);
  const vtkIdType depthOffset = std::accumulate(
    numberOfTrees.data(), &numberOfTrees[filePiece], htgTemporalOffsets.DepthPerTreeOffset);
  const vtkIdType descriptorOffset = std::accumulate(descriptorSizes.data(),
    &descriptorSizes[filePiece], htgTemporalOffsets.DescriptorsOffset, sumByteSizes);
  const vtkIdType maskOffset = std::accumulate(
    numberOfCells.data(), &numberOfCells[filePiece], htgTemporalOffsets.MaskOffset, sumByteSizes);
  const vtkIdType partOffset = filePiece + htgTemporalOffsets.PartOffset;

  const vtkIdType depthLimit = this->MaximumLevelsToReadByDefaultForAMR > 0
    ? static_cast<vtkIdType>(this->MaximumLevelsToReadByDefaultForAMR)
    : std::numeric_limits<unsigned int>::max();

  std::array<int, 3> dimensions;
  if (!this->Impl->GetAttribute("Dimensions", 1, dimensions.data()))
  {
    vtkErrorMacro("Missing HyperTreeGrid 'Dimensions' top-level attribute");
    return 0;
  }

  // Check the number of non-null pieces prior to this one to get the coordinate offset
  // Null partitions won't have valid coordinate arrays, including the one being read
  int nonNullPieces = 0;
  for (int piece = 0; piece <= filePiece; piece++)
  {
    if (numberOfCells[piece] > 0)
    {
      nonNullPieces++;
    }
  }
  // Take off offset from the current piece, but make sure offset is at least 0
  nonNullPieces = std::max(0, nonNullPieces - 1);

  const vtkIdType XCoordsOffset =
    htgTemporalOffsets.XCoordinatesOffset + nonNullPieces * dimensions[0];
  const vtkIdType YCoordsOffset =
    htgTemporalOffsets.YCoordinatesOffset + nonNullPieces * dimensions[1];
  const vtkIdType ZCoordsOffset =
    htgTemporalOffsets.ZCoordinatesOffset + nonNullPieces * dimensions[2];

  // Build trees from descriptors
  if (!this->Impl->ReadHyperTreeGridData(pieceData,
        this->DataArraySelection[vtkDataObject::AttributeTypes::CELL], cellOffset, treeIdsOffset,
        depthOffset, descriptorOffset, maskOffset, partOffset, verticesPerDepthOffset,
        XCoordsOffset, YCoordsOffset, ZCoordsOffset, depthLimit, this->Step))
  {
    vtkErrorMacro("Failed to read HyperTreeGrid file");
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkHDFReader::RequestData(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** vtkNotUsed(inputVector), vtkInformationVector* outputVector)
{
  if (this->Stream)
  {
    this->Stream->Seek(0, vtkResourceStream::SeekDirection::Begin);
    if (!this->Impl->Open(this->Stream))
    {
      return 0;
    }
  }
  else if (!this->Impl->Open(this->FileName))
  {
    return 0;
  }

  this->CompositeCachePath.clear();
  vtkInformation* outInfo = outputVector->GetInformationObject(0);
  if (!outInfo)
  {
    this->Impl->Close();
    return 0;
  }
  vtkDataObject* output = outInfo->Get(vtkDataObject::DATA_OBJECT());
  if (!output)
  {
    this->Impl->Close();
    return 0;
  }

  if (!this->OutputCache || this->OutputCache->GetDataObjectType() != output->GetDataObjectType())
  {
    this->OutputCache = vtkSmartPointer<vtkDataObject>::Take(output->NewInstance());
  }
  bool result = ReadData(outInfo, this->OutputCache);
  output->ShallowCopy(this->OutputCache);

  if (this->GetHasTemporalData())
  {
    // do this at the end because using cache may override this.
    output->GetInformation()->Set(vtkDataObject::DATA_TIME_STEP(), this->TimeValue);
  }
  this->Impl->Close();

  return result ? 1 : 0;
}

//----------------------------------------------------------------------------
bool vtkHDFReader::ReadData(vtkInformation* outInfo, vtkDataObject* data)
{
  const std::string cachePath = this->CompositeCachePath;
  int ok = 1;
  if (this->GetHasTemporalData())
  {
    double* values = outInfo->Get(vtkStreamingDemandDrivenPipeline::TIME_STEPS());
    if (!values)
    {
      vtkErrorMacro("Expected TIME_STEPS key for temporal data");
      return false;
    }
    if (outInfo->Has(vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP()))
    {
      double requestedValue = outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_TIME_STEP());
      this->Step = std::distance(values,
                     std::upper_bound(values, values + this->NumberOfSteps, requestedValue)) -
        1;
      this->Step = std::min(std::max<vtkIdType>(this->Step, 0), this->NumberOfSteps - 1);
      data->GetInformation()->Set(vtkDataObject::DATA_TIME_STEP(), this->TimeValue);
    }
    this->TimeValue = values[this->Step];
  }

  int dataSetType = this->Impl->GetDataSetType();
  if (dataSetType == VTK_IMAGE_DATA)
  {
    vtkImageData* imageData = vtkImageData::SafeDownCast(data);
    ok = this->Read(outInfo, imageData);
  }
  else if (dataSetType == VTK_RECTILINEAR_GRID)
  {
    ok = this->Read(outInfo, vtkRectilinearGrid::SafeDownCast(data));
  }
  else if (dataSetType == VTK_STRUCTURED_GRID)
  {
    ok = this->Read(outInfo, vtkStructuredGrid::SafeDownCast(data));
  }
  else if (dataSetType == VTK_UNSTRUCTURED_GRID)
  {
    ok = this->Read(
      outInfo, vtkUnstructuredGrid::SafeDownCast(data), vtkPartitionedDataSet::SafeDownCast(data));
  }
  else if (dataSetType == VTK_TABLE)
  {
    ok = this->Read(outInfo, vtkTable::SafeDownCast(data));
  }
  else if (dataSetType == VTK_POLY_DATA)
  {
    ok = this->Read(
      outInfo, vtkPolyData::SafeDownCast(data), vtkPartitionedDataSet::SafeDownCast(data));
  }
  else if (dataSetType == VTK_OVERLAPPING_AMR)
  {
    vtkOverlappingAMR* amr = vtkOverlappingAMR::SafeDownCast(data);
    ok = this->Read(outInfo, amr);
  }
  else if (dataSetType == VTK_HYPER_TREE_GRID)
  {
    ok = this->Read(
      outInfo, vtkHyperTreeGrid::SafeDownCast(data), vtkPartitionedDataSet::SafeDownCast(data));
  }
  else if (dataSetType == VTK_PARTITIONED_DATA_SET_COLLECTION)
  {
    ok = this->Read(outInfo, vtkPartitionedDataSetCollection::SafeDownCast(data));
  }
  else if (dataSetType == VTK_MULTIBLOCK_DATA_SET)
  {
    ok = this->Read(outInfo, vtkMultiBlockDataSet::SafeDownCast(data));
  }
  else
  {
    vtkErrorMacro("HDF dataset type unknown: " << dataSetType);
    return false;
  }

  return ok && this->ReadFieldArrays(data, cachePath);
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
std::string vtkHDFReader::GetAttributeOriginalIdName(vtkIdType attribute)
{
  return this->AttributesOriginalIdName.at(attribute);
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
void vtkHDFReader::SetAttributeOriginalIdName(vtkIdType attribute, const std::string& name)
{
  this->AttributesOriginalIdName.emplace(attribute, name);
}

//----------------------------------------------------------------------------
vtkMTimeType vtkHDFReader::GetMTime()
{
  auto mtime = this->Superclass::GetMTime();
  if (this->Stream)
  {
    mtime = std::max(mtime, this->Stream->GetMTime());
  }
  return mtime;
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
bool vtkHDFReader::GetUseCache()
{
  return this->UseCache;
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
void vtkHDFReader::SetUseCache(bool use)
{
  if (this->UseCache != use)
  {
    this->UseCache = use;
    this->Modified();
  }
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
void vtkHDFReader::UseCacheOn()
{
  this->SetUseCache(true);
}

//----------------------------------------------------------------------------
// VTK_DEPRECATED_IN_9_7_0
void vtkHDFReader::UseCacheOff()
{
  this->SetUseCache(false);
}

VTK_ABI_NAMESPACE_END
