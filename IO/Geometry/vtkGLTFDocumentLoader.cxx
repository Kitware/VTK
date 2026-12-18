// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkGLTFDocumentLoader.h"

#include "vtkArrayDispatch.h"
#include "vtkAssume.h"
#include "vtkBase64Utilities.h"
#include "vtkCellArrayIterator.h"
#include "vtkCommand.h"
#include "vtkExecutive.h"
#include "vtkFileResourceStream.h"
#include "vtkFloatArray.h"
#include "vtkGLTFDocumentLoaderInternals.h"
#include "vtkGLTFUtils.h"
#include "vtkGenericDataArray.h"
#include "vtkImageData.h"
#include "vtkImageReader2.h"
#include "vtkImageReader2Collection.h"
#include "vtkImageReader2Factory.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkIntArray.h"
#include "vtkJPEGReader.h"
#include "vtkMath.h"
#include "vtkMemoryResourceStream.h"
#include "vtkPNGReader.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkQuaternion.h"
#include "vtkStringFormatter.h"
#include "vtkTransform.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnsignedShortArray.h"

#include "vtksys/SystemTools.hxx"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <sstream>

// gltf uses hard coded numbers to represent data types
// they match the definitions from gl.h but are redefined below to avoid including vtkOpenGL.h
#define GL_BYTE 0x1400
#define GL_UNSIGNED_BYTE 0x1401
#define GL_SHORT 0x1402
#define GL_UNSIGNED_SHORT 0x1403
#define GL_INT 0x1404
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406

#define GL_CLAMP_TO_EDGE 0x812F
#define GL_REPEAT 0x2901

#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601

VTK_ABI_NAMESPACE_BEGIN
namespace
{
//------------------------------------------------------------------------------
void PrepareGaussianSplattingArrays(vtkPolyData* geometry)
{
  vtkPointData* pointData = geometry->GetPointData();
  const vtkIdType numberOfPoints = geometry->GetNumberOfPoints();

  // Match VTK quaternion order
  vtkDataArray* rotation = pointData->GetArray("KHR_gaussian_splatting:ROTATION");
  if (rotation)
  {
    if (rotation->GetNumberOfComponents() == 4)
    {
      for (vtkIdType i = 0; i < rotation->GetNumberOfTuples(); ++i)
      {
        double tuple[4];
        rotation->GetTuple(i, tuple);
        std::rotate(tuple, tuple + 3, tuple + 4);
        rotation->SetTuple(i, tuple);
      }
    }
  }

  // Create base colors from the degree-zero spherical harmonic coefficient.
  vtkFloatArray* sh0 =
    vtkFloatArray::SafeDownCast(pointData->GetArray("KHR_gaussian_splatting:SH_DEGREE_0_COEF_0"));
  if (sh0 && sh0->GetNumberOfComponents() == 3 && sh0->GetNumberOfTuples() == numberOfPoints)
  {
    vtkNew<vtkUnsignedCharArray> colorArray;
    colorArray->SetName("color");
    colorArray->SetNumberOfComponents(3);
    colorArray->SetNumberOfTuples(sh0->GetNumberOfTuples());
    for (vtkIdType i = 0; i < sh0->GetNumberOfTuples(); ++i)
    {
      float value[3];
      sh0->GetTypedTuple(i, value);

      unsigned char rgb[3];
      for (int j = 0; j < 3; ++j)
      {
        // It is assumed the color space specified in the file is srgb_rec709_display
        // A conversion might be needed if the color space differs.
        rgb[j] = static_cast<unsigned char>(
          std::clamp(0.5 + value[j] / std::sqrt(4.0 * vtkMath::Pi()), 0.0, 1.0) * 255.0);
      }
      colorArray->SetTypedTuple(i, rgb);
    }

    // COLOR_0 is glTF's standard per-vertex color. Splat files can include it as a fallback
    // for viewers that draw the primitive as a plain point cloud. The splat colors, "color",
    // derived from KHR_gaussian_splatting:SH_DEGREE_0_COEF_0, replace it as the active scalars,
    // which removes it, so add it back as a named array.
    vtkSmartPointer<vtkDataArray> fallbackColor = pointData->GetScalars();
    pointData->SetScalars(colorArray);
    if (fallbackColor)
    {
      fallbackColor->SetName("COLOR_0");
      pointData->AddArray(fallbackColor);
    }
  }

  // glTF stores one RGB array per coefficient. Pack each complete degree into
  // the mapper's RGB-interleaved unsigned-char layout, ordered by m = -l,...,+l.
  const char* names[] = { "sh_degree_1", "sh_degree_2", "sh_degree_3" };
  for (int degree = 1; degree <= 3; ++degree)
  {
    const int count = 2 * degree + 1;
    std::array<vtkDataArray*, 7> coefficients{};
    for (int coefficient = 0; coefficient < count; ++coefficient)
    {
      const std::string name = "KHR_gaussian_splatting:SH_DEGREE_" + vtk::to_string(degree) +
        "_COEF_" + vtk::to_string(coefficient);
      auto* array = pointData->GetArray(name.c_str());
      if (!array || array->GetNumberOfComponents() != 3 ||
        array->GetNumberOfTuples() != numberOfPoints)
      {
        // Higher degrees require every coefficient in the preceding degrees.
        return;
      }
      coefficients[coefficient] = array;
    }

    vtkNew<vtkUnsignedCharArray> encoded;
    encoded->SetName(names[degree - 1]);
    encoded->SetNumberOfComponents(3 * count);
    encoded->SetNumberOfTuples(numberOfPoints);
    for (vtkIdType point = 0; point < encoded->GetNumberOfTuples(); ++point)
    {
      for (int coefficient = 0; coefficient < count; ++coefficient)
      {
        for (int channel = 0; channel < 3; ++channel)
        {
          const double value = coefficients[coefficient]->GetComponent(point, channel);
          encoded->SetTypedComponent(point, 3 * coefficient + channel,
            static_cast<unsigned char>(127.5 * (std::clamp(value, -1.0, 1.0) + 1.0)));
        }
      }
    }
    pointData->AddArray(encoded);
  }
}

//------------------------------------------------------------------------------
vtkIdType GetNumberOfCellsForPrimitive(int mode, int cellSize, int numberOfIndices)
{
  if (cellSize <= 0)
  {
    vtkWarningWithObjectMacro(nullptr, "Invalid cell size. Ignoring connectivity.");
    return 0;
  }
  switch (mode)
  {
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLES:
    case vtkGLTFDocumentLoaderInternals::GL_LINES:
    case vtkGLTFDocumentLoaderInternals::GL_POINTS:
      return numberOfIndices / cellSize;
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_FAN:
      return numberOfIndices - 2;
    case vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP:
      return numberOfIndices;
    case vtkGLTFDocumentLoaderInternals::GL_LINE_STRIP:
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_STRIP:
      return 1; // Number of strips
    default:
      vtkWarningWithObjectMacro(nullptr, "Invalid primitive draw mode. Ignoring connectivity.");
      return 0;
  }
}

//------------------------------------------------------------------------------
void GenerateIndicesForPrimitive(vtkGLTFDocumentLoader::Primitive& primitive)
{
  primitive.Indices = vtkSmartPointer<vtkCellArray>::New();

  vtkIdType nVert = primitive.Geometry->GetPoints()->GetNumberOfPoints();

  // Handles cases where we need a single cell
  if (primitive.Mode == vtkGLTFDocumentLoaderInternals::GL_LINE_STRIP ||
    primitive.Mode == vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_STRIP ||
    primitive.Mode == vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP)
  {
    primitive.Indices->AllocateEstimate(1, 1);
    std::vector<vtkIdType> cell(nVert);
    // Append all indices
    std::iota(cell.begin(), cell.end(), 0);
    if (primitive.Mode == vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP)
    {
      cell.push_back(0);
    }
    primitive.Indices->InsertNextCell(static_cast<vtkIdType>(cell.size()), cell.data());
  }
  else
  {
    vtkIdType nCells = GetNumberOfCellsForPrimitive(primitive.Mode, primitive.CellSize, nVert);
    primitive.Indices->AllocateEstimate(nCells, 1);
    std::vector<vtkIdType> cell(primitive.CellSize, 0);
    for (int cellId = 0; cellId < nCells; cellId++)
    {
      // Triangle fan (for each vertex N, create primitive {0, n-1, n})
      if (primitive.Mode == vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_FAN)
      {
        cell[0] = 0;
        cell[1] = cellId + 1;
        cell[2] = cellId + 2;
      }
      else
      {
        std::iota(cell.begin(), cell.end(), primitive.CellSize * cellId);
      }
      primitive.Indices->InsertNextCell(primitive.CellSize, cell.data());
    }
  }
}
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkGLTFDocumentLoader);

/** Metadata loading **/
//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadModelMetaDataFromFile(const std::string& fileName)
{
  // Setup file resource and URI loader
  auto fullPath = vtksys::SystemTools::CollapseFullPath(fileName);
  auto file = vtkSmartPointer<vtkFileResourceStream>::New();
  if (!file->Open(fullPath.c_str()))
  {
    vtkErrorMacro("Failed to open file " << fullPath);
    return false;
  }

  vtkNew<vtkURILoader> loader;
  if (!loader->SetBaseFileName(fullPath))
  {
    vtkErrorMacro("Failed to set " << fullPath << " as base URI");
    return false;
  }

  if (!this->LoadModelMetaDataFromStream(file, loader))
  {
    return false;
  }

  this->InternalModel->FileName = std::move(fullPath); // store filename
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadModelMetaDataFromStream(
  vtkResourceStream* stream, vtkURILoader* loader, bool quiet)
{
  // Create new Model and delete previous one
  this->InternalModel = std::make_shared<Model>();
  this->InternalModel->Stream = stream;

  if (loader)
  {
    this->InternalModel->URILoader = loader;
  }
  else
  {
    // Use a default URI loader if user doesn't provide one, so we can still load data URIs.
    this->InternalModel->URILoader = vtkSmartPointer<vtkURILoader>::New();
  }

  vtkGLTFDocumentLoaderInternals impl;
  impl.Self = this;

  if (!impl.LoadModelMetaData(quiet, this->IsBinary, this->UsedExtensions))
  {
    this->InternalModel = nullptr;
    return false;
  }

  return true;
}

/** Data loading **/
//------------------------------------------------------------------------------
template <typename Type>
struct vtkGLTFDocumentLoader::BufferDataExtractionWorker
{
  unsigned int ByteOffset;
  int ByteStride;
  int Count;
  const std::vector<char>* Inbuf;
  int NumberOfComponents;
  bool Normalized = false;
  bool NormalizeTuples = false;
  bool LoadTangents = false;

  /**
   * Extracts data from a binary buffer into a typed vtk array.
   * If NormalizeTuples is set to true, tuples will be normalized between 0 and 1
   * If normalized is set to true, normalized integers will be converted to float
   */
  template <typename ArrayType>
  void operator()(ArrayType* output)
  {
    if (output == nullptr)
    {
      return;
    }

    VTK_ASSUME(output->GetNumberOfComponents() == this->NumberOfComponents);

    if (this->LoadTangents)
    {
      output->SetNumberOfComponents(3);
    }

    size_t size = sizeof(Type);

    // If a special stride value is not specified, the step size is equal to the size of an
    // element.
    size_t step = this->ByteStride == 0 ? this->NumberOfComponents * size : this->ByteStride;

    output->ReserveTuples(this->Count);

    // keeps track of the last tuple's index. Only used if this->NormalizeTuples is set to true
    int tupleCount = 0;
    // iterate across elements
    for (auto it = this->Inbuf->begin() + this->ByteOffset;
         it != this->Inbuf->begin() + this->ByteOffset + this->Count * step; it += step)
    {
      // iterate across element components
      for (auto elemIt = it; elemIt != it + this->NumberOfComponents * size; elemIt += size)
      {
        if (this->LoadTangents && (elemIt - it) == 3 * static_cast<int>(size))
        {
          break;
        }
        Type val;
        std::copy(elemIt, elemIt + size, reinterpret_cast<char*>(&val));
        if (this->Normalized)
        {
          // Convert from normalized integer ([min val;max val]) to normalized real ([0.0;1.0] for
          // unsigned types, or [-1.0;1.0] for signed types), using the specification's equations
          float max = static_cast<float>(std::numeric_limits<Type>::max());
          float realVal = 0.0f;
          if (std::numeric_limits<Type>::is_signed)
          {
            realVal = vtkMath::Max(val / max, -1.0f);
          }
          else
          {
            realVal = val / max;
          }
          output->InsertNextValue(realVal);
        }
        else
        {
          output->InsertNextValue(val);
        }
      }
      // normalize the previous tuple

      if (this->NormalizeTuples)
      {
        std::vector<double> tuple(output->GetNumberOfComponents(), 0);
        output->GetTuple(tupleCount, tuple.data());
        // compute sum
        double tupleSum = std::accumulate(tuple.begin(), tuple.end(), 0.0);
        // check sum value
        if (tupleSum != 1 && tupleSum != 0)
        {
          // normalize
          for (int i = 0; i < output->GetNumberOfComponents(); i++)
          {
            tuple[i] /= tupleSum;
            output->SetComponent(tupleCount, i, tuple[i]);
          }
        }
        tupleCount++;
      }
    }
  }
};

//------------------------------------------------------------------------------
struct vtkGLTFDocumentLoader::AccessorLoadingWorker
{
  const std::vector<Accessor>* Accessors;
  const std::vector<BufferView>* BufferViews;
  const std::vector<std::vector<char>>* Buffers;
  int AccessorId;
  AccessorType ExpectedType;
  bool NormalizeTuples = false;
  bool Result = false;
  bool LoadTangents = false;

  /**
   * Maps ComponentType value to actual component type, then calls
   * ExecuteBufferDataExtractionWorker, forwarding template types and parameters.
   */
  template <typename ArrayType>
  bool DispatchWorkerExecutionByComponentType(
    ArrayType* output, const Accessor& accessor, const BufferView& bufferView)
  {
    switch (accessor.ComponentTypeValue)
    {
      case ComponentType::BYTE:
        return this->ExecuteBufferDataExtractionWorker<int8_t, ArrayType>(
          output, accessor, bufferView);
      case ComponentType::UNSIGNED_BYTE:
        return this->ExecuteBufferDataExtractionWorker<uint8_t, ArrayType>(
          output, accessor, bufferView);
      case ComponentType::SHORT:
        return this->ExecuteBufferDataExtractionWorker<int16_t, ArrayType>(
          output, accessor, bufferView);
      case ComponentType::UNSIGNED_SHORT:
        return this->ExecuteBufferDataExtractionWorker<uint16_t, ArrayType>(
          output, accessor, bufferView);
      case ComponentType::UNSIGNED_INT:
        return this->ExecuteBufferDataExtractionWorker<uint32_t, ArrayType>(
          output, accessor, bufferView);
      case ComponentType::FLOAT:
        return this->ExecuteBufferDataExtractionWorker<float, ArrayType>(
          output, accessor, bufferView);
      default:
        return false;
    }
  }

  /**
   * Determines vtkArrayDispatch type, then calls DispatchWorkerExecutionByComponentType,
   * forwarding template types and parameters.
   */
  template <typename ArrayType>
  bool DispatchWorkerExecution(
    ArrayType* output, const Accessor& accessor, const BufferView& bufferView)
  {
    return this->DispatchWorkerExecutionByComponentType<ArrayType>(output, accessor, bufferView);
  }

  /**
   * Creates a new BufferDataExtractionWorker, initializes it and starts its execution
   */
  template <typename ComponentType, typename ArrayType>
  bool ExecuteBufferDataExtractionWorker(
    ArrayType* output, const Accessor& accessor, const BufferView& bufferView)
  {
    if (bufferView.Buffer < 0 || bufferView.Buffer >= static_cast<int>(this->Buffers->size()))
    {
      vtkErrorWithObjectMacro(nullptr, "Invalid buffer index:" << bufferView.Buffer);
      return false;
    }

    // Create worker
    BufferDataExtractionWorker<ComponentType> worker;
    // Set worker parameters
    worker.ByteOffset = bufferView.ByteOffset + accessor.ByteOffset;
    worker.ByteStride = bufferView.ByteStride;
    worker.Count = accessor.Count;
    worker.Inbuf = &this->Buffers->operator[](bufferView.Buffer);
    worker.Normalized = accessor.Normalized;
    worker.NormalizeTuples = this->NormalizeTuples;
    worker.NumberOfComponents = accessor.NumberOfComponents;
    worker.LoadTangents = this->LoadTangents;

    // Start worker execution
    worker(output);
    return true;
  }

  void Setup(int accessorId, vtkGLTFDocumentLoader::AccessorType expectedType)
  {
    this->AccessorId = accessorId;
    this->ExpectedType = expectedType;
  }

  template <typename ArrayType>
  void operator()(ArrayType* output)
  {
    this->Result = false;
    // Checks
    if (this->Accessors == nullptr || this->Buffers == nullptr || this->BufferViews == nullptr)
    {
      return;
    }
    int nbAccessors = static_cast<int>(this->Accessors->size());
    if (output == nullptr || this->AccessorId < 0 || this->AccessorId >= nbAccessors)
    {
      return;
    }
    const Accessor& accessor = this->Accessors->operator[](this->AccessorId);
    if (accessor.Type != this->ExpectedType)
    {
      return;
    }

    // Load base accessor data
    if (accessor.BufferView >= 0 &&
      accessor.BufferView < static_cast<int>(this->BufferViews->size()))
    {
      const BufferView& bufferView = this->BufferViews->operator[](accessor.BufferView);

      output->SetNumberOfComponents(GetNumberOfComponentsForType(this->ExpectedType));

      if (!DispatchWorkerExecution<ArrayType>(output, accessor, bufferView))
      {
        this->Result = false;
        return;
      }
    }
    else if (!accessor.IsSparse)
    {
      return;
    }

    // Load sparse accessor data
    if (accessor.IsSparse)
    {
      // If accessor.bufferview is undefined, the accessor is initialized as an array of zeroes
      if (accessor.BufferView < 0)
      {
        output->SetNumberOfComponents(accessor.NumberOfComponents);
        output->ReserveTuples(accessor.Count);
        output->Fill(0);
      }

      const Accessor::Sparse& sparse = accessor.SparseObject;
      const BufferView& indicesBufferView = BufferViews->operator[](sparse.IndicesBufferView);
      const BufferView& valuesBufferView = BufferViews->operator[](sparse.ValuesBufferView);

      // Load indices
      vtkNew<vtkIntArray> sparseIndices;
      sparseIndices->SetNumberOfComponents(1);

      Accessor mockIndicesAccessor = accessor;
      mockIndicesAccessor.Count = sparse.Count;
      mockIndicesAccessor.ByteOffset = sparse.IndicesByteOffset;
      mockIndicesAccessor.NumberOfComponents = 1;
      mockIndicesAccessor.ComponentTypeValue = sparse.IndicesComponentType;

      if (!DispatchWorkerExecution<vtkIntArray>(
            sparseIndices, mockIndicesAccessor, indicesBufferView))
      {
        this->Result = false;
        return;
      }

      // Load values
      vtkNew<ArrayType> sparseValues;
      sparseValues->SetNumberOfComponents(accessor.NumberOfComponents);

      Accessor mockValuesAccessor = accessor;
      mockValuesAccessor.Count = sparse.Count;
      mockValuesAccessor.ByteOffset = sparse.ValuesByteOffset;

      if (!DispatchWorkerExecution<ArrayType>(
            sparseValues.GetPointer(), mockValuesAccessor, valuesBufferView))
      {
        this->Result = false;
        return;
      }

      // Replace values into original (non sparse) array
      for (int id = 0; id < sparseIndices->GetNumberOfValues(); id++)
      {
        int index = sparseIndices->GetValue(id);
        // Get tuple from sparse values array
        std::vector<typename ArrayType::ValueType> tuple(sparseValues->GetNumberOfComponents());
        sparseValues->GetTypedTuple(id, tuple.data());
        // Set corresponding tuple in output
        output->SetTypedTuple(index, tuple.data());
      }
    }
    this->Result = true;
  }
};

namespace
{
//------------------------------------------------------------------------------
/**
 * Extracts a primitive's connectivity indices, and stores the corresponding cells into a
 * vtkCellArray.
 */
template <typename Type>
void ExtractAndCastCellBufferData(const std::vector<char>& inbuf,
  vtkSmartPointer<vtkCellArray> output, unsigned int byteOffset, int byteStride, int count,
  int numberOfComponents, int mode = vtkGLTFDocumentLoaderInternals::GL_TRIANGLES)
{
  if (output == nullptr)
  {
    return;
  }

  // Compute the step between each value
  size_t size = sizeof(Type);
  size_t step = byteStride == 0 ? size : byteStride;

  // Compute cell size
  vtkIdType cellSize = numberOfComponents;
  if (mode == vtkGLTFDocumentLoaderInternals::GL_LINE_STRIP ||
    mode == vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_STRIP)
  {
    cellSize = count;
  }
  else if (mode == vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP)
  {
    cellSize = count + 1;
  }

  // Preallocate cells
  vtkIdType nCells = GetNumberOfCellsForPrimitive(mode, numberOfComponents, count);
  output->AllocateEstimate(nCells, 1);

  std::vector<vtkIdType> currentCell(cellSize);

  // Loop iterators
  auto accessorBegin = inbuf.begin() + byteOffset;
  auto accessorEnd = accessorBegin + count * step;

  // Will be used to read each buffer value
  Type val;

  if (mode == vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_FAN)
  {
    // The first two iterations set currentCell[0] and currentCell[1], then for each iteration, we
    // read the current index into currentCell[2], insert the new cell into the output array, then
    // set currentCell[1] to currentCell[2]
    size_t i = 0;
    for (auto it = accessorBegin; it != accessorEnd; it += step)
    {
      // Read the current value
      std::copy(it, it + size, reinterpret_cast<char*>(&val));
      currentCell[i] = static_cast<vtkIdType>(val);

      // First two iterations: set currentCell[0] then currentCell[1]
      if (it <= accessorBegin + step)
      {
        i++;
      }
      // Following iterations: insert the new cell into the output array, then save the current
      // index value into currentCell[1]
      else
      {
        output->InsertNextCell(static_cast<vtkIdType>(currentCell.size()), currentCell.data());
        // Save the current third triangle index to be the second index of the next triangle cell
        currentCell[1] = currentCell[2];
      }
    }
  }
  else
  {
    auto cellPosition = currentCell.begin();

    // Iterate across the buffer's elements
    for (auto it = accessorBegin; it != accessorEnd; it += step)
    {
      // Read the current index value from the buffer
      std::copy(it, it + size, reinterpret_cast<char*>(&val));
      // Append the current index value to the cell
      *cellPosition = static_cast<vtkIdType>(val);
      // Advance the iterator
      cellPosition++;

      // When we have read all of the current cell's components, insert it into the cell array
      if (cellPosition == currentCell.end())
      {
        output->InsertNextCell(static_cast<vtkIdType>(currentCell.size()), currentCell.data());
        // Start creating the new cell
        cellPosition = currentCell.begin();
      }
    }

    // In case of a line loop, we need to append the first index value at the end of the cell, then
    // insert the cell into the cell array
    if (mode == vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP)
    {
      currentCell.back() = currentCell[0];
      output->InsertNextCell(cellSize, currentCell.data());
    }
  }
}
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::ExtractPrimitiveAccessorData(Primitive& primitive)
{
  // Load connectivity
  if (primitive.IndicesId >= 0)
  {
    // Load indices
    if (primitive.IndicesId >= static_cast<int>(this->InternalModel->Accessors.size()))
    {
      vtkErrorMacro("Invalid indices id for primitive");
      return false;
    }
    auto accessor = this->InternalModel->Accessors[primitive.IndicesId];
    auto bufferView = this->InternalModel->BufferViews[accessor.BufferView];

    if (accessor.Type != AccessorType::SCALAR)
    {
      vtkErrorMacro(
        "Invalid accessor.type value for primitive connectivity loading. Expected 'SCALAR'");
      return false;
    }
    auto& buffer = this->InternalModel->Buffers[bufferView.Buffer];

    primitive.Indices = vtkSmartPointer<vtkCellArray>::New();
    unsigned int byteOffset = accessor.ByteOffset + bufferView.ByteOffset;

    switch (accessor.ComponentTypeValue)
    {
      case ComponentType::UNSIGNED_BYTE:
        ExtractAndCastCellBufferData<uint8_t>(buffer, primitive.Indices, byteOffset,
          bufferView.ByteStride, accessor.Count, primitive.CellSize, primitive.Mode);
        break;
      case ComponentType::UNSIGNED_SHORT:
        ExtractAndCastCellBufferData<uint16_t>(buffer, primitive.Indices, byteOffset,
          bufferView.ByteStride, accessor.Count, primitive.CellSize, primitive.Mode);
        break;
      case ComponentType::UNSIGNED_INT:
        ExtractAndCastCellBufferData<uint32_t>(buffer, primitive.Indices, byteOffset,
          bufferView.ByteStride, accessor.Count, primitive.CellSize, primitive.Mode);
        break;
      default:
        vtkErrorMacro("Invalid accessor.componentType for primitive connectivity. Expected either "
                      "GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT or GL_UNSIGNED_INT.");
        return false;
    }
  }
  else
  {
    primitive.Indices = nullptr;
  }

  if (!this->ExtractPrimitiveAttributes(primitive))
  {
    vtkErrorMacro("Error loading mesh.primitive.attributes");
    return false;
  }
  if ((primitive.Indices != nullptr) && (!primitive.AttributeValues.empty()))
  {
    /* Get the elements count of the first associated accessor */
    /* Probably those counts should be the same for all associated accessor but it needs to be
     * checked */
    auto& [key, value] = *primitive.AttributeValues.begin();
    vtkIdType elementCount = value->GetNumberOfTuples();
    /* Iterate through indices and check them to be within boundaries */
    vtkSmartPointer<vtkCellArrayIterator> it =
      vtk::TakeSmartPointer(primitive.Indices->NewIterator());
    while (!it->IsDoneWithTraversal())
    {
      vtkIdList* cell = it->GetCurrentCell();
      for (vtkIdType i = 0; i < cell->GetNumberOfIds(); i++)
      {
        auto id = cell->GetId(i);
        if ((id < 0) || (id >= elementCount))
        {
          vtkErrorMacro("Invalid index in primitive");
          return false;
        }
      }
      it->GoToNextCell();
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::ExtractPrimitiveAttributes(Primitive& primitive)
{
  AccessorLoadingWorker worker;
  worker.Accessors = &(this->InternalModel->Accessors);
  worker.BufferViews = &(this->InternalModel->BufferViews);
  worker.Buffers = &(this->InternalModel->Buffers);
  using AttributeArrayTypes =
    vtkTypeList::Create<vtkFloatArray, vtkIntArray, vtkUnsignedShortArray>;

  // Load all attributes
  for (auto& attributePair : primitive.AttributeIndices)
  {
    if (attributePair.second < 0 ||
      attributePair.second >= static_cast<int>(this->InternalModel->Accessors.size()))
    {
      vtkErrorMacro("Invalid accessor index: " << attributePair.second);
      return false;
    }

    Accessor accessor = this->InternalModel->Accessors[attributePair.second];
    // Create array
    if (attributePair.first == "JOINTS_0")
    {
      primitive.AttributeValues[attributePair.first] =
        vtkSmartPointer<vtkUnsignedShortArray>::New();
    }
    else
    {
      primitive.AttributeValues[attributePair.first] = vtkSmartPointer<vtkFloatArray>::New();
    }

    worker.NormalizeTuples = attributePair.first == "WEIGHTS_0";
    worker.LoadTangents = attributePair.first == "TANGENT";

    // Read data
    worker.Setup(attributePair.second, accessor.Type);
    vtkArrayDispatch::DispatchByArray<AttributeArrayTypes>::Execute(
      primitive.AttributeValues[attributePair.first], worker);

    if (!worker.Result)
    {
      vtkErrorMacro("Error loading mesh.primitive attribute '" << attributePair.first << "'");
      return false;
    }
  }

  worker.NormalizeTuples = false;
  worker.LoadTangents = false;

  // Load morph targets
  for (auto& target : primitive.Targets)
  {
    for (auto& attributePair : target.AttributeIndices)
    {
      if (attributePair.first != "POSITION" && attributePair.first != "NORMAL" &&
        attributePair.first != "TANGENT")
      {
        vtkWarningMacro(
          "Invalid attribute name for morph target: " << attributePair.first << " ignoring.");
        continue;
      }
      Accessor accessor = this->InternalModel->Accessors[attributePair.second];
      target.AttributeValues[attributePair.first] = vtkSmartPointer<vtkFloatArray>::New();
      worker.Setup(attributePair.second, accessor.Type);
      vtkArrayDispatch::DispatchByArray<AttributeArrayTypes>::Execute(
        target.AttributeValues[attributePair.first], worker);
      if (!worker.Result)
      {
        vtkErrorMacro(
          "Error loading mesh.primitive.target attribute '" << attributePair.first << "'");
        return false;
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadAnimationData()
{
  if (!this->LoadAnimation)
  {
    // Skip loading animation key frames
    return true;
  }
  AccessorLoadingWorker worker;
  worker.Accessors = &(this->InternalModel->Accessors);
  worker.BufferViews = &(this->InternalModel->BufferViews);
  worker.Buffers = &(this->InternalModel->Buffers);

  using AttributeArrayTypes = vtkTypeList::Create<vtkFloatArray>;

  for (Animation& animation : this->InternalModel->Animations)
  {
    float maxDuration = 0;
    std::set<float> allTimestamps;
    for (Animation::Sampler& sampler : animation.Samplers)
    {
      // Create arrays
      sampler.InputData = vtkSmartPointer<vtkFloatArray>::New();
      sampler.OutputData = vtkSmartPointer<vtkFloatArray>::New();

      // Load inputs (time stamps)
      worker.Setup(sampler.Input, AccessorType::SCALAR);
      vtkArrayDispatch::DispatchByArray<AttributeArrayTypes>::Execute(sampler.InputData, worker);
      if (!worker.Result)
      {
        vtkErrorMacro(
          "Error loading animation.sampler.input buffer data for animation " << animation.Name);
        return false;
      }
      // Get max duration
      float duration = sampler.InputData->GetValueRange()[1];
      maxDuration = vtkMath::Max(maxDuration, duration);

      // fill allTimestamps
      for (vtkIdType i = 0; i < sampler.InputData->GetNumberOfValues(); i++)
      {
        allTimestamps.emplace(sampler.InputData->GetValue(i));
      }

      // Load outputs (frame data)
      worker.Setup(sampler.Output, this->InternalModel->Accessors[sampler.Output].Type);
      vtkArrayDispatch::DispatchByArray<AttributeArrayTypes>::Execute(sampler.OutputData, worker);
      if (!worker.Result)
      {
        vtkErrorMacro(
          "Error loading animation.sampler.output buffer data for animation " << animation.Name);
        return false;
      }

      // Get actual tuple size when loading morphing weights
      unsigned int numberOfComponents = sampler.OutputData->GetNumberOfComponents();
      // If we're loading T/R/S, tuple size is already set (to 3 or 4) in outputdata.
      if (numberOfComponents ==
        vtkGLTFDocumentLoader::GetNumberOfComponentsForType(AccessorType::SCALAR))
      {
        unsigned int nInput = sampler.InputData->GetNumberOfValues();
        unsigned int nOutput = sampler.OutputData->GetNumberOfValues();

        if (sampler.Interpolation == Animation::Sampler::InterpolationMode::CUBICSPLINE)
        {
          nOutput /= 3;
        }

        if (nInput == 0 || nOutput % nInput != 0)
        {
          // Output size has to be a multiple of the Input size, or we're missing data
          vtkErrorMacro("Invalid animation.sampler data. The number of outputs should be a "
                        "multiple of the number of inputs");
          return false;
        }
        numberOfComponents = nOutput / nInput;
      }
      sampler.OutputData->SetNumberOfComponents(numberOfComponents);
    }
    animation.Duration = maxDuration;
    animation.AllTimestamps = std::move(allTimestamps);
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadImageData()
{
  if (!this->LoadImages)
  {
    // Skip loading model images
    return true;
  }

  size_t numberOfMeshes = this->InternalModel->Meshes.size();
  size_t numberOfImages = this->InternalModel->Images.size();
  for (size_t i = 0; i < numberOfImages; i++)
  {
    auto& image = this->InternalModel->Images[i];
    vtkSmartPointer<vtkImageReader2> reader;
    vtkSmartPointer<vtkResourceStream> stream;
    std::vector<std::uint8_t> buffer;

    // If image is defined via bufferview index
    if (image.BufferView >= 0 &&
      image.BufferView < static_cast<int>(this->InternalModel->BufferViews.size()))
    {
      BufferView& bufferView = this->InternalModel->BufferViews[image.BufferView];
      int bufferId = bufferView.Buffer;
      if (bufferId < 0 || bufferId >= static_cast<int>(this->InternalModel->Buffers.size()))
      {
        vtkErrorMacro("Invalid bufferView.buffer value for bufferView " << bufferView.Name);
        return false;
      }

      vtkNew<vtkMemoryResourceStream> imgStream;
      imgStream->SetBuffer(this->InternalModel->Buffers[bufferId].data() + bufferView.ByteOffset,
        this->InternalModel->Buffers[bufferId].size());
      stream = imgStream;
    }
    else // If image is defined via uri
    {
      stream = this->InternalModel->URILoader->Load(image.Uri);
      if (!stream)
      {
        vtkErrorMacro("Invalid Uri:" << image.Uri);
        return false;
      }
    }

    // According to the spec, mime-type must be defined with BufferView
    if (image.MimeType == "image/jpeg")
    {
      reader = vtkSmartPointer<vtkJPEGReader>::New();
    }
    else if (image.MimeType == "image/png")
    {
      reader = vtkSmartPointer<vtkPNGReader>::New();
    }
    else
    {
      // If not specified or unknown, find a reader using the image reader factory
      vtkNew<vtkImageReader2Collection> availableReaders;
      vtkImageReader2Factory::GetRegisteredReaders(availableReaders);

      vtkCollectionSimpleIterator iterator;
      vtkImageReader2* currentReader;
      for (availableReaders->InitTraversal(iterator);
           (currentReader = availableReaders->GetNextImageReader2(iterator));)
      {
        if (currentReader->CanReadFile(stream))
        {
          reader = vtkSmartPointer<vtkImageReader2>::Take(currentReader->NewInstance());
          break;
        }
      }

      if (!reader)
      {
        // It is valid to declare image types supported by extensions,
        // as long as they are not required by the scene, so this is not considered an error.
        // Instead, we set the image data to null and continue. If the image is actually used by the
        // scene, an error will occur later when we attempt to render it. However, if it is not
        // used, there is no reason to fail the entire loading process just because we cannot read
        // an unused image.
        vtkWarningMacro("No reader found for image with mime type '"
          << image.MimeType << "' and uri '" << image.Uri << "'. Image will be set to null.");
        image.ImageData = nullptr;
        continue;
      }
    }

    reader->SetStream(stream);
    bool status = reader->GetExecutive()->Update();
    image.ImageData = reader->GetOutput();

    if (!status || !image.ImageData)
    {
      vtkErrorMacro("Failed to read an image");
      return false;
    }

    double progress =
      (i + numberOfMeshes + 1) / static_cast<double>(numberOfMeshes + numberOfImages);
    this->InvokeEvent(vtkCommand::ProgressEvent, &progress);
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadSkinMatrixData()
{
  if (!this->LoadSkinMatrix)
  {
    // Skip loading the skin bind matrices
    return true;
  }
  AccessorLoadingWorker worker;
  worker.Accessors = &(this->InternalModel->Accessors);
  worker.BufferViews = &(this->InternalModel->BufferViews);
  worker.Buffers = &(this->InternalModel->Buffers);

  using AttributeArrayTypes = vtkTypeList::Create<vtkFloatArray, vtkIntArray>;

  for (Skin& skin : this->InternalModel->Skins)
  {
    if (skin.InverseBindMatricesAccessorId < 0)
    {
      // Default is an identity matrix
      vtkNew<vtkMatrix4x4> id;
      id->Identity();
      skin.InverseBindMatrices.emplace_back(id);
      continue;
    }
    vtkNew<vtkFloatArray> matrixValues;
    worker.Setup(skin.InverseBindMatricesAccessorId, AccessorType::MAT4);
    vtkArrayDispatch::DispatchByArray<AttributeArrayTypes>::Execute(matrixValues, worker);

    size_t totalNumberOfComponents =
      skin.Joints.size() * vtkGLTFDocumentLoader::GetNumberOfComponentsForType(AccessorType::MAT4);
    if (!worker.Result ||
      static_cast<size_t>(matrixValues->GetNumberOfValues()) != totalNumberOfComponents)
    {
      vtkErrorMacro("Error loading skin.invertBindMatrices data");
      return false;
    }

    for (unsigned int matrixId = 0; matrixId < skin.Joints.size(); matrixId++)
    {
      vtkNew<vtkMatrix4x4> matrix;
      matrix->DeepCopy(matrixValues->GetTuple(matrixId));
      matrix->Transpose();
      skin.InverseBindMatrices.emplace_back(matrix);
    }
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadModelData(const std::vector<char>& glbBuffer)
{
  vtkGLTFDocumentLoaderInternals impl;
  impl.Self = this;

  if (this->InternalModel == nullptr)
  {
    vtkErrorMacro("Error loading model data: metadata was not loaded");
    return false;
  }

  // Push optional glB buffer
  if (!glbBuffer.empty())
  {
    this->InternalModel->Buffers.push_back(glbBuffer);
  }

  if (!impl.LoadBuffers(!glbBuffer.empty()))
  {
    return false;
  }

  this->PrepareData();

  // Read primitive attributes from buffers
  size_t numberOfMeshes = this->InternalModel->Meshes.size();
  size_t numberOfImages = this->InternalModel->Images.size();
  for (size_t i = 0; i < numberOfMeshes; i++)
  {
    for (Primitive& primitive : this->InternalModel->Meshes[i].Primitives)
    {
      if (!this->ExtractPrimitiveAccessorData(primitive))
      {
        return false;
      }
    }
    double progress = (i + 1) / static_cast<double>(numberOfMeshes + numberOfImages);
    this->InvokeEvent(vtkCommand::ProgressEvent, static_cast<void*>(&progress));
  }
  // Read additional buffer data
  if (!this->LoadAnimationData())
  {
    return false;
  }
  if (!this->LoadImageData())
  {
    return false;
  }
  return this->LoadSkinMatrixData();
}

/** vtk object building and animation operations **/
//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::ApplyAnimation(float t, int animationId, bool forceStep)
{
  const Animation& animation = this->InternalModel->Animations[animationId];
  for (const Animation::Channel& channel : animation.Channels)
  {
    if (channel.TargetNode >= static_cast<int>(this->InternalModel->Nodes.size()))
    {
      vtkErrorMacro("Invalid target node");
      return false;
    }

    Node& node = this->InternalModel->Nodes[channel.TargetNode];
    const Animation::Sampler& sampler = animation.Samplers[channel.Sampler];

    std::vector<float>* target;

    size_t numberOfComponents = 0;
    switch (channel.TargetPath)
    {
      case Animation::Channel::PathType::ROTATION:
        numberOfComponents =
          vtkGLTFDocumentLoader::GetNumberOfComponentsForType(AccessorType::VEC4);
        target = &(node.Rotation);
        break;
      case Animation::Channel::PathType::TRANSLATION:
        numberOfComponents =
          vtkGLTFDocumentLoader::GetNumberOfComponentsForType(AccessorType::VEC3);
        target = &(node.Translation);
        break;
      case Animation::Channel::PathType::SCALE:
        numberOfComponents =
          vtkGLTFDocumentLoader::GetNumberOfComponentsForType(AccessorType::VEC3);
        target = &(node.Scale);
        break;
      case Animation::Channel::PathType::WEIGHTS:
        numberOfComponents = node.InitialWeights.size();
        if (numberOfComponents == 0)
        {
          int nbMeshes = static_cast<int>(this->InternalModel->Meshes.size());
          if (node.Mesh < 0 || node.Mesh > nbMeshes)
          {
            vtkErrorMacro("Invalid node.mesh value.");
            return false;
          }
          numberOfComponents = this->InternalModel->Meshes[node.Mesh].Weights.size();
        }
        target = &(node.Weights);
        break;
      default:
        vtkErrorMacro(
          "Invalid animation.channel.target.path value for animation " << animation.Name);
        return false;
    }
    target->clear();
    target->reserve(numberOfComponents);
    sampler.GetInterpolatedData(t, numberOfComponents, target, forceStep,
      channel.TargetPath == Animation::Channel::PathType::ROTATION);
    node.UpdateTransform();
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::ResetAnimation(int animationId)
{
  const Animation& animation = this->InternalModel->Animations[animationId];
  for (const Animation::Channel& channel : animation.Channels)
  {
    if (channel.TargetNode >= static_cast<int>(this->InternalModel->Nodes.size()))
    {
      vtkWarningMacro("Invalid target node, skipping reset");
      continue;
    }

    Node& node = this->InternalModel->Nodes[channel.TargetNode];
    switch (channel.TargetPath)
    {
      case Animation::Channel::PathType::ROTATION:
        node.Rotation = node.InitialRotation;
        break;
      case Animation::Channel::PathType::TRANSLATION:
        node.Translation = node.InitialTranslation;
        break;
      case Animation::Channel::PathType::SCALE:
        node.Scale = node.InitialScale;
        break;
      case Animation::Channel::PathType::WEIGHTS:
        node.Weights = node.InitialWeights;
        break;
      default:
        vtkErrorMacro(
          "Invalid animation.channel.target.path value for animation " << animation.Name);
    }
    node.UpdateTransform();
  }
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::BuildPolyDataFromPrimitive(Primitive& primitive)
{
  // Positions
  primitive.Geometry = vtkSmartPointer<vtkPolyData>::New();
  if (primitive.AttributeValues.count("POSITION"))
  {
    primitive.Geometry->SetPoints(vtkSmartPointer<vtkPoints>::New());
    primitive.Geometry->GetPoints()->SetData(primitive.AttributeValues["POSITION"]);
    primitive.AttributeValues.erase("POSITION");
  }

  // Connectivity
  if (primitive.Indices == nullptr)
  {
    if (primitive.Geometry->GetPoints() == nullptr)
    {
      vtkErrorMacro("Primitive points are not initialized");
      return false;
    }
    GenerateIndicesForPrimitive(primitive);
  }
  switch (primitive.Mode)
  {
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLES:
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_FAN:
      primitive.Geometry->SetPolys(primitive.Indices);
      break;
    case vtkGLTFDocumentLoaderInternals::GL_LINES:
    case vtkGLTFDocumentLoaderInternals::GL_LINE_STRIP:
    case vtkGLTFDocumentLoaderInternals::GL_LINE_LOOP:
      primitive.Geometry->SetLines(primitive.Indices);
      break;
    case vtkGLTFDocumentLoaderInternals::GL_POINTS:
      primitive.Geometry->SetVerts(primitive.Indices);
      break;
    case vtkGLTFDocumentLoaderInternals::GL_TRIANGLE_STRIP:
      primitive.Geometry->SetStrips(primitive.Indices);
      break;
    default:
      vtkWarningMacro("Invalid primitive draw mode. Ignoring connectivity.");
  }

  // Other attributes

  // Set array names
  for (const auto& it : primitive.AttributeValues)
  {
    it.second->SetName(it.first.c_str());
  }

  auto pointData = primitive.Geometry->GetPointData();
  if (primitive.AttributeValues.count("NORMAL"))
  {
    pointData->SetNormals(primitive.AttributeValues["NORMAL"]);
    primitive.AttributeValues.erase("NORMAL");
  }
  if (primitive.AttributeValues.count("TANGENT"))
  {
    pointData->SetTangents(primitive.AttributeValues["TANGENT"]);
    primitive.AttributeValues.erase("TANGENT");
  }
  if (primitive.AttributeValues.count("COLOR_0"))
  {
    pointData->SetScalars(primitive.AttributeValues["COLOR_0"]);
    primitive.AttributeValues.erase("COLOR_0");
  }

  // A GlTF material can have multiple textures, but, in VTK, "Using multiple texture coordinates
  // for the same model is not supported." so we'll just pick one
  int mainTexCoordSet = 0;
  if (primitive.Material != -1)
  {
    const auto& material = this->InternalModel->Materials[primitive.Material];
    for (const vtkGLTFDocumentLoader::TextureInfo& info :
      { material.PbrMetallicRoughness.BaseColorTexture, material.EmissiveTexture,
        material.NormalTexture, material.OcclusionTexture,
        material.PbrMetallicRoughness.MetallicRoughnessTexture, material.SpecularTexture,
        material.SpecularColorTexture })
    {
      if (info.Index != -1)
      {
        mainTexCoordSet = info.TexCoord;
        break;
      }
    }
  }

  // Set the main TCoords
  std::string mainTCoordName = "TEXCOORD_" + vtk::to_string(mainTexCoordSet);
  if (primitive.AttributeValues.count(mainTCoordName))
  {
    pointData->SetTCoords(primitive.AttributeValues[mainTCoordName]);
    primitive.AttributeValues.erase(mainTCoordName);
  }

  // Add all other texture coordinates as secondary arrays, and then remove them
  // from primitive.AttributeValues
  for (auto it = primitive.AttributeValues.begin(); it != primitive.AttributeValues.end();)
  {
    if (it->first.rfind("TEXCOORD_", 0) == 0)
    {
      it->second->SetName(it->first.c_str());
      pointData->AddArray(it->second);
      it = primitive.AttributeValues.erase(it);
    }
    else
    {
      ++it;
    }
  }

  // Spec only requires 1 set of 4 joints/weights per vert.
  // only those are loaded for now.
  if (primitive.AttributeValues.count("JOINTS_0"))
  {
    pointData->AddArray(primitive.AttributeValues["JOINTS_0"]);
    primitive.AttributeValues.erase("JOINTS_0");
  }
  if (primitive.AttributeValues.count("WEIGHTS_0"))
  {
    pointData->AddArray(primitive.AttributeValues["WEIGHTS_0"]);
    primitive.AttributeValues.erase("WEIGHTS_0");
  }
  // Add remaining attributes
  if (!primitive.AttributeValues.empty())
  {
    for (auto& attributePair : primitive.AttributeValues)
    {
      attributePair.second->SetName(attributePair.first.c_str());
      pointData->AddArray(attributePair.second);
    }
  }

  if (!primitive.ExtensionMetaData.KHRGaussianSplattingMetaData.Kernel.empty())
  {
    PrepareGaussianSplattingArrays(primitive.Geometry);
  }

  // Add morph targets
  int targetId = 0;
  for (auto& target : primitive.Targets)
  {
    std::string name;
    if (target.AttributeValues.count("POSITION"))
    {
      name = "target" + vtk::to_string(targetId) + "_position";
      target.AttributeValues["POSITION"]->SetName(name.c_str());
      pointData->AddArray(target.AttributeValues["POSITION"]);
    }
    if (target.AttributeValues.count("NORMAL"))
    {
      name = "target" + vtk::to_string(targetId) + "_normal";
      target.AttributeValues["NORMAL"]->SetName(name.c_str());
      pointData->AddArray(target.AttributeValues["NORMAL"]);
    }
    if (target.AttributeValues.count("TANGENT"))
    {
      name = "target" + vtk::to_string(targetId) + "_tangent";
      target.AttributeValues["TANGENT"]->SetName(name.c_str());
      pointData->AddArray(target.AttributeValues["TANGENT"]);
    }
    targetId++;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::BuildPolyDataFromSkin(Skin& skin)
{
  if (skin.Skeleton >= 0 && skin.Skeleton < static_cast<int>(this->InternalModel->Nodes.size()))
  {
    skin.Armature = vtkSmartPointer<vtkPolyData>::New();

    vtkNew<vtkPoints> points;
    points->SetNumberOfPoints(skin.Joints.size());

    vtkNew<vtkCellArray> vertices;

    std::vector<int> nodeMapping(this->InternalModel->Nodes.size(), -1);

    for (size_t i = 0; i < skin.Joints.size(); i++)
    {
      if (skin.Joints[i] >= static_cast<int>(nodeMapping.size()))
      {
        // invalid index
        return false;
      }

      double p[3] = {};

      auto trs = this->InternalModel->Nodes[skin.Joints[i]].GlobalTransform;
      if (trs)
      {
        p[0] = trs->GetElement(0, 3);
        p[1] = trs->GetElement(1, 3);
        p[2] = trs->GetElement(2, 3);
      }

      points->SetPoint(i, p);

      vtkIdType vId = i;
      vertices->InsertNextCell(1, &vId);

      nodeMapping[skin.Joints[i]] = static_cast<int>(i);
    }

    vtkNew<vtkCellArray> lines;

    std::function<bool(int)> VisitJoint = [&](int nodeIndex)
    {
      const Node& node = this->InternalModel->Nodes[nodeIndex];

      int mappedNode = nodeMapping[nodeIndex];

      if (mappedNode == -1)
      {
        return false;
      }

      for (int childIndex : node.Children)
      {
        int mappedChild = nodeMapping[childIndex];

        if (mappedChild == -1)
        {
          return false;
        }

        lines->InsertNextCell({ mappedNode, mappedChild });
        VisitJoint(childIndex);
      }

      return true;
    };

    skin.Armature->SetPoints(points);
    skin.Armature->SetVerts(vertices);
    skin.Armature->SetLines(lines);

    return VisitJoint(skin.Skeleton);
  }

  return false;
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::Node::UpdateTransform()
{
  this->Transform->Identity();

  if (this->TRSLoaded)
  {
    std::vector<float> rotationValues = this->InitialRotation;
    std::vector<float> scale = this->InitialScale;
    std::vector<float> translation = this->InitialTranslation;

    if (!this->Translation.empty())
    {
      translation = this->Translation;
    }
    if (!this->Rotation.empty())
    {
      rotationValues = this->Rotation;
    }
    if (!this->Scale.empty())
    {
      scale = this->Scale;
    }
    // Rotate quaternions to match vtk's representation
    std::rotate(
      std::begin(rotationValues), std::begin(rotationValues) + 3, std::end(rotationValues));
    // Initialize quaternion
    vtkQuaternion<float> rotation;
    rotation.Normalize();
    rotation.Set(rotationValues.data());

    float rotationMatrix[3][3];
    rotation.ToMatrix3x3(rotationMatrix);

    // Apply transformations
    for (int i = 0; i < 3; i++)
    {
      for (int j = 0; j < 3; j++)
      {
        this->Transform->SetElement(i, j, scale[j] * rotationMatrix[i][j]);
      }
      this->Transform->SetElement(i, 3, translation[i]);
    }
  }
  else
  {
    this->Transform->DeepCopy(this->Matrix);
  }
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::Animation::Sampler::GetInterpolatedData(float timeValue,
  size_t numberOfComponents, std::vector<float>* output, bool forceStep, bool isRotation) const
{
  // Find the previous and following keyframes
  vtkIdType prevKeyFrameId = 0;

  vtkIdType nextKeyFrameId =
    std::upper_bound(this->InputData->Begin(), this->InputData->End(), timeValue) -
    this->InputData->Begin();

  // If we didn't find the next keyframe, that means t is over the animation's duration.
  vtkIdType numberOfKeyFrames = this->InputData->GetNumberOfTuples();
  if (nextKeyFrameId == numberOfKeyFrames)
  {
    nextKeyFrameId = numberOfKeyFrames - 1;
    prevKeyFrameId = nextKeyFrameId;
    timeValue = this->InputData->GetValue(nextKeyFrameId);
  }

  // Animation hasn't started yet.
  else if (nextKeyFrameId == 0)
  {
    prevKeyFrameId = 0;
    timeValue = this->InputData->GetValue(prevKeyFrameId);
  }
  else
  {
    prevKeyFrameId = nextKeyFrameId - 1;
  }

  // Check if we are on an exact time stamp
  const bool exact = this->InputData->GetValue(prevKeyFrameId) == timeValue;
  // linear or spline interpolation
  if (this->Interpolation != Animation::Sampler::InterpolationMode::STEP && !exact && !forceStep)
  {
    // Normalize t. Set to zero when at the first keyframe, and set to one when at the last keyframe
    float tNorm = 0;
    float tDelta = 0;
    if (prevKeyFrameId == 0 && nextKeyFrameId == 0)
    {
      tNorm = 0;
    }
    else if (prevKeyFrameId == numberOfKeyFrames - 1 && nextKeyFrameId == numberOfKeyFrames - 1)
    {
      tNorm = 1;
    }
    else
    {
      const float prevTime = this->InputData->GetValue(prevKeyFrameId);
      const float nextTime = this->InputData->GetValue(nextKeyFrameId);
      tDelta = nextTime - prevTime;
      tNorm = (timeValue - prevTime) / tDelta;
    }

    if (this->Interpolation == Animation::Sampler::InterpolationMode::LINEAR)
    {
      std::vector<float> prevTuple(numberOfComponents);
      std::vector<float> nextTuple(numberOfComponents);
      this->OutputData->GetTypedTuple(prevKeyFrameId, prevTuple.data());
      this->OutputData->GetTypedTuple(nextKeyFrameId, nextTuple.data());

      // If interpolating rotations, we need to use SLERP,
      if (isRotation)
      {
        std::rotate(std::begin(prevTuple), std::begin(prevTuple) + 3, std::end(prevTuple));
        std::rotate(std::begin(nextTuple), std::begin(nextTuple) + 3, std::end(nextTuple));

        vtkQuaternion<float> prevQuaternion(prevTuple.data());
        vtkQuaternion<float> nextQuaternion(nextTuple.data());

        auto interpolatedQuat = prevQuaternion.Slerp(tNorm, nextQuaternion);
        interpolatedQuat.Normalize();

        output->insert(output->end(), interpolatedQuat.GetData(), interpolatedQuat.GetData() + 4);
        std::rotate(output->begin(), output->begin() + 1, output->end());
      }
      else
      {
        // Linear interpolation between the previous and following tuples
        for (size_t i = 0; i < numberOfComponents; i++)
        {
          output->push_back((1 - tNorm) * prevTuple[i] + tNorm * nextTuple[i]);
        }
      }
    }
    // Cubic spline interpolation
    // This implementation follows the glTF specification:
    // https://github.com/KhronosGroup/glTF/tree/master/specification/2.0#appendix-c-spline-interpolation
    else
    {
      std::vector<float> v0(numberOfComponents);
      std::vector<float> v1(numberOfComponents);
      std::vector<float> a(numberOfComponents);
      std::vector<float> b(numberOfComponents);

      // Three tuples per frame: in-tangent, point, out-tangent
      this->OutputData->GetTypedTuple(3 * prevKeyFrameId + 1, v0.data());
      this->OutputData->GetTypedTuple(3 * nextKeyFrameId + 1, v1.data());
      this->OutputData->GetTypedTuple(3 * nextKeyFrameId, a.data());
      this->OutputData->GetTypedTuple(3 * prevKeyFrameId + 2, b.data());

      const float tSquare = tNorm * tNorm;
      const float tCube = tSquare * tNorm;

      const float c0 = 2 * tCube - 3 * tSquare + 1;
      const float c1 = tDelta * (tCube - 2 * tSquare + tNorm);
      const float c2 = -2 * tCube + 3 * tSquare;
      const float c3 = tDelta * (tCube - tSquare);

      for (size_t i = 0; i < numberOfComponents; i++)
      {
        output->push_back(c0 * v0[i] + c1 * b[i] + c2 * v1[i] + c3 * a[i]);
      }

      // Normalize the resulting quaternion
      if (isRotation)
      {
        std::rotate(output->begin(), output->begin() + 3, output->end());
        vtkQuaternion<float> quaternion(output->data());
        quaternion.Normalize();
        float* data = quaternion.GetData();
        std::copy(data, data + 4, output->begin());
        std::rotate(output->begin(), output->begin() + 1, output->end());
      }
    }
  }
  else
  {
    // Cubic spline implementation for timestamp hit
    const size_t index = this->Interpolation == Animation::Sampler::InterpolationMode::CUBICSPLINE
      ? (3 * prevKeyFrameId + 1) * numberOfComponents
      : prevKeyFrameId * numberOfComponents;
    for (size_t i = index; i < index + numberOfComponents; i++)
    {
      output->push_back(this->OutputData->GetValue(static_cast<vtkIdType>(i)));
    }
  }
}

/** File operations **/
//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadFileBuffer(
  const std::string& fileName, std::vector<char>& glbBuffer)
{
  vtkNew<vtkFileResourceStream> file;
  if (!file->Open(fileName.c_str()))
  {
    return false;
  }

  return this->LoadStreamBuffer(file, glbBuffer);
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::LoadStreamBuffer(
  vtkResourceStream* stream, std::vector<char>& glbBuffer)
{
  stream->Seek(this->GLBStart, vtkResourceStream::SeekDirection::Begin);

  // Get base information
  std::array<char, 4> magic;
  if (stream->Read(magic.data(), magic.size()) != magic.size())
  {
    return false;
  }

  if (std::strncmp(magic.data(), "glTF", 4) != 0)
  {
    return false;
  }

  std::uint32_t version;
  std::uint32_t fileLength;
  std::vector<vtkGLTFUtils::ChunkInfoType> chunkInfo;
  if (!vtkGLTFUtils::ExtractGLBFileInformation(
        stream, version, fileLength, this->GLBStart, chunkInfo))
  {
    vtkErrorMacro("Invalid .glb file");
    return false;
  }

  // Look for BIN chunk while updating fstream position
  stream->Seek(this->GLBStart + vtkGLTFUtils::GLBHeaderSize + vtkGLTFUtils::GLBChunkHeaderSize,
    vtkResourceStream::SeekDirection::Begin);
  for (auto& chunk : chunkInfo)
  {
    if (std::memcmp(chunk.first.data(), "BIN\0", 4) == 0)
    {
      // Read chunk data into output vector
      std::vector<char> binData;
      binData.resize(chunk.second);
      if (stream->Read(binData.data(), chunk.second) != chunk.second)
      {
        vtkErrorMacro("Failed to read BIN chunk from .glb file");
        return false;
      }

      glbBuffer.insert(glbBuffer.end(), binData.begin(), binData.begin() + chunk.second);

      return true;
    }

    // Jump to next chunk
    stream->Seek(
      chunk.second + vtkGLTFUtils::GLBChunkHeaderSize, vtkResourceStream::SeekDirection::Current);
  }

  vtkErrorMacro("Could not find any valid BIN chunks in file");
  return false;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::BuildModelVTKGeometry()
{
  if (this->InternalModel == nullptr)
  {
    vtkErrorMacro("Error building model data: metadata was not loaded");
    return false;
  }

  // Build poly data
  for (Mesh& mesh : this->InternalModel->Meshes)
  {
    for (Primitive& primitive : mesh.Primitives)
    {
      if (!this->BuildPolyDataFromPrimitive(primitive))
      {
        vtkErrorMacro("Error building poly data for primitives");
        return false;
      }
    }
  }
  // Compute global transforms
  for (const auto& scene : this->InternalModel->Scenes)
  {
    for (unsigned int node : scene.Nodes)
    {
      this->BuildGlobalTransforms(node, nullptr);
    }
  }
  // Build armatures
  for (Skin& skin : this->InternalModel->Skins)
  {
    this->BuildPolyDataFromSkin(skin);
  }

  return true;
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::BuildGlobalTransforms(
  unsigned int nodeIndex, vtkSmartPointer<vtkMatrix4x4> parentTransform)
{
  if (nodeIndex >= this->InternalModel->Nodes.size())
  {
    return;
  }
  Node& node = this->InternalModel->Nodes[nodeIndex];

  node.GlobalTransform = vtkSmartPointer<vtkMatrix4x4>::New();
  node.GlobalTransform->DeepCopy(node.Transform);
  if (parentTransform != nullptr)
  {
    vtkMatrix4x4::Multiply4x4(parentTransform, node.GlobalTransform, node.GlobalTransform);
  }
  for (auto childId : node.Children)
  {
    this->BuildGlobalTransforms(childId, node.GlobalTransform);
  }
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::BuildGlobalTransforms()
{
  for (const auto& scene : this->InternalModel->Scenes)
  {
    for (unsigned int node : scene.Nodes)
    {
      this->BuildGlobalTransforms(node, nullptr);
    }
  }
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
std::shared_ptr<vtkGLTFDocumentLoader::Model> vtkGLTFDocumentLoader::GetInternalModel()
{
  return std::shared_ptr<Model>(this->InternalModel);
}

//------------------------------------------------------------------------------
std::vector<std::string> vtkGLTFDocumentLoader::GetSupportedExtensions()
{
  return { "KHR_lights_punctual", "KHR_materials_unlit", "KHR_texture_transform",
    "KHR_materials_ior", "KHR_materials_specular", "KHR_mesh_quantization",
    "KHR_gaussian_splatting" };
}

//------------------------------------------------------------------------------
const std::vector<std::string>& vtkGLTFDocumentLoader::GetUsedExtensions()
{
  return this->UsedExtensions;
}

//------------------------------------------------------------------------------
bool vtkGLTFDocumentLoader::GetIsBinary()
{
  return this->IsBinary;
}

/** types and enums **/
//------------------------------------------------------------------------------
unsigned int vtkGLTFDocumentLoader::GetNumberOfComponentsForType(
  vtkGLTFDocumentLoader::AccessorType type)
{
  switch (type)
  {
    case AccessorType::SCALAR:
      return 1;
    case AccessorType::VEC2:
      return 2;
    case AccessorType::VEC3:
      return 3;
    case AccessorType::VEC4:
      return 4;
    case AccessorType::MAT2:
      return 4;
    case AccessorType::MAT3:
      return 9;
    case AccessorType::MAT4:
      return 16;
    default:
      return 0;
  }
}

//------------------------------------------------------------------------------
void vtkGLTFDocumentLoader::ComputeJointMatrices(const Model& model, const Skin& skin, Node& node,
  std::vector<vtkSmartPointer<vtkMatrix4x4>>& jointMats)
{
  jointMats.clear();
  jointMats.reserve(skin.Joints.size());

  vtkNew<vtkMatrix4x4> inverseMeshGlobal;
  vtkMatrix4x4::Invert(node.GlobalTransform, inverseMeshGlobal);

  for (unsigned int jointId = 0; jointId < skin.Joints.size(); jointId++)
  {
    const Node& jointNode = model.Nodes[skin.Joints[jointId]];

    /**
     * Joint matrices:
     * jointMatrix(j) =
     * globalTransformOfNodeThatTheMeshIsAttachedTo^-1 *
     * globalTransformOfJointNode(j) *
     * inverseBindMatrixForJoint(j);
     * The mesh will be transformed (using vtkWeightedTransformFilter) using this matrix:
     * mat4 skinMat =
     * weight.x * jointMatrix[joint.x] +
     * weight.y * jointMatrix[joint.y] +
     * weight.z * jointMatrix[joint.z] +
     * weight.w * jointMatrix[joint.w];
     */

    vtkNew<vtkMatrix4x4> jointMat;
    vtkMatrix4x4::Multiply4x4(
      jointNode.GlobalTransform, skin.InverseBindMatrices[jointId], jointMat);
    vtkMatrix4x4::Multiply4x4(inverseMeshGlobal, jointMat, jointMat);

    jointMats.emplace_back(jointMat);
  }
}
VTK_ABI_NAMESPACE_END
