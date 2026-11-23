// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUVolumeRayCastMapperInternals.h"

#include "Private/vtkWebGPUVolumeOpacityExtremes.h"

#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUVolumeRayCastCoordinatorInternals.h"

#include "vtkAbstractMapper.h"
#include "vtkAlgorithm.h"
#include "vtkAlgorithmOutput.h"
#include "vtkColorTransferFunction.h"
#include "vtkDataArray.h"
#include "vtkDataObject.h"
#include "vtkDataSetAttributes.h"
#include "vtkDemandDrivenPipeline.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkMultiVolume.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkSMPTools.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
constexpr int TableSize = vtkWebGPUVolumeTransferFunctionSize;

//------------------------------------------------------------------------------
std::uint16_t PackHalf(float value)
{
  std::uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  const std::uint32_t sign = (bits >> 16) & 0x8000u;
  const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
  const std::uint32_t mantissa = bits & 0x7FFFFFu;
  if (exponent <= 0)
  {
    return static_cast<std::uint16_t>(sign);
  }
  if (exponent >= 31)
  {
    return static_cast<std::uint16_t>(sign | 0x7C00u);
  }
  return static_cast<std::uint16_t>(
    sign | (static_cast<std::uint32_t>(exponent) << 10) | (mantissa >> 13));
}

//------------------------------------------------------------------------------
// Scalar extremes of every cell, including one voxel of overlap on the far side so the range also
// covers what interpolation can produce inside the cell, and with them the extremes of the whole
// component, in \a range, which every voxel has been looked at for by then.
template <typename T>
void MeasureCells(const T* texels, int components, int component, const int dimensions[3],
  int cellSize, const int cellDimensions[3], std::vector<float>& minimum,
  std::vector<float>& maximum, double range[2])
{
  const vtkIdType sliceStride = static_cast<vtkIdType>(dimensions[0]) * dimensions[1];
  const std::size_t count =
    static_cast<std::size_t>(cellDimensions[0]) * cellDimensions[1] * cellDimensions[2];
  minimum.resize(count);
  maximum.resize(count);
  // What each layer of cells found, kept in the type of the data so that the range is exact.
  std::vector<T> layerLow(cellDimensions[2], std::numeric_limits<T>::max());
  std::vector<T> layerHigh(cellDimensions[2], std::numeric_limits<T>::lowest());

  // This is every voxel of the volume, each time it changes. A cell is a short run of each row
  // it covers, too short to be compared many voxels at a time, so the rows a line of cells
  // covers are first folded into one, at their full length, and that one is cut into cells.
  vtkSMPTools::For(0, cellDimensions[2],
    [&](vtkIdType begin, vtkIdType end)
    {
      const int width = dimensions[0];
      std::vector<T> columnLow(width);
      std::vector<T> columnHigh(width);
      for (int bz = static_cast<int>(begin); bz < static_cast<int>(end); ++bz)
      {
        const int z0 = bz * cellSize;
        const int z1 = std::min(z0 + cellSize, dimensions[2] - 1);
        for (int by = 0; by < cellDimensions[1]; ++by)
        {
          const int y0 = by * cellSize;
          const int y1 = std::min(y0 + cellSize, dimensions[1] - 1);
          std::fill(columnLow.begin(), columnLow.end(), std::numeric_limits<T>::max());
          std::fill(columnHigh.begin(), columnHigh.end(), std::numeric_limits<T>::lowest());
          T* low = columnLow.data();
          T* high = columnHigh.data();
          for (int z = z0; z <= z1; ++z)
          {
            for (int y = y0; y <= y1; ++y)
            {
              const vtkIdType row = z * sliceStride + static_cast<vtkIdType>(y) * dimensions[0];
              const T* run = texels + row * components + component;
              if (components == 1)
              {
                for (int x = 0; x < width; ++x)
                {
                  low[x] = std::min(low[x], run[x]);
                  high[x] = std::max(high[x], run[x]);
                }
              }
              else
              {
                for (int x = 0; x < width; ++x)
                {
                  low[x] = std::min(low[x], run[x * components]);
                  high[x] = std::max(high[x], run[x * components]);
                }
              }
            }
          }

          const std::size_t line = (static_cast<std::size_t>(bz) * cellDimensions[1] + by) *
            static_cast<std::size_t>(cellDimensions[0]);
          for (int bx = 0; bx < cellDimensions[0]; ++bx)
          {
            const int x0 = bx * cellSize;
            const int x1 = std::min(x0 + cellSize, width - 1);
            T cellLow = low[x0];
            T cellHigh = high[x0];
            for (int x = x0 + 1; x <= x1; ++x)
            {
              cellLow = std::min(cellLow, low[x]);
              cellHigh = std::max(cellHigh, high[x]);
            }
            minimum[line + bx] = static_cast<float>(cellLow);
            maximum[line + bx] = static_cast<float>(cellHigh);
            layerLow[bz] = std::min(layerLow[bz], cellLow);
            layerHigh[bz] = std::max(layerHigh[bz], cellHigh);
          }
        }
      }
    });

  range[0] = static_cast<double>(*std::min_element(layerLow.begin(), layerLow.end()));
  range[1] = static_cast<double>(*std::max_element(layerHigh.begin(), layerHigh.end()));
}

} // anonymous namespace

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastMapper::vtkInternals::ReleaseGraphicsResources()
{
  for (auto& entry : this->InputCache)
  {
    entry.second.CellSize = 0;
    entry.second.DataTime = 0;
    entry.second.TransferFunctionTime = 0;
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastMapper::vtkInternals::WantsStreaming(int port, vtkInformation* info)
{
  // A mask and a second transfer function axis are whole volumes of their own, and are read whole.
  if (info == nullptr || this->Self->GetMaskInput() != nullptr ||
    this->Self->GetTransfer2DYAxisArray() != nullptr)
  {
    return false;
  }
  const auto known = this->Streams.find(port);
  if (known != this->Streams.end() && known->second.Refused)
  {
    return false;
  }
  if (!info->Has(vtkAlgorithm::CAN_PRODUCE_SUB_EXTENT()) ||
    info->Get(vtkAlgorithm::CAN_PRODUCE_SUB_EXTENT()) == 0 ||
    !info->Has(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT()))
  {
    return false;
  }
  int whole[6];
  info->Get(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), whole);
  double voxels = 1.0;
  for (int i = 0; i < 3; ++i)
  {
    voxels *= std::max(0, whole[2 * i + 1] - whole[2 * i] + 1);
  }
  if (voxels <= 0.0)
  {
    return false;
  }
  // Small enough to hold is faster to read in one go, so only what would not fit is streamed.
  vtkInformation* field = vtkDataObject::GetActiveFieldInformation(
    info, vtkDataObject::FIELD_ASSOCIATION_POINTS, vtkDataSetAttributes::SCALARS);
  const int type = field != nullptr && field->Has(vtkDataObject::FIELD_ARRAY_TYPE())
    ? field->Get(vtkDataObject::FIELD_ARRAY_TYPE())
    : VTK_FLOAT;
  const int components = field != nullptr && field->Has(vtkDataObject::FIELD_NUMBER_OF_COMPONENTS())
    ? field->Get(vtkDataObject::FIELD_NUMBER_OF_COMPONENTS())
    : 1;
  const double bytes = voxels * vtkDataArray::GetDataTypeSize(type) * components;
  return bytes > static_cast<double>(this->Self->GetStreamingThresholdMB()) * 1024.0 * 1024.0;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastMapper::vtkInternals::UpdateStream(int port)
{
  Stream& stream = this->Streams[port];
  stream.Active = false;

  if (this->Self->GetNumberOfInputConnections(port) < 1)
  {
    return false;
  }
  vtkAlgorithmOutput* connection = this->Self->GetInputConnection(port, 0);
  vtkAlgorithm* source = connection != nullptr ? connection->GetProducer() : nullptr;
  if (source == nullptr)
  {
    return false;
  }
  const int sourcePort = connection->GetIndex();
  source->UpdateInformation();
  vtkInformation* info = source->GetOutputInformation(sourcePort);
  if (info == nullptr)
  {
    return false;
  }

  // Anything upstream changing starts the port over, including a refusal to stream it.
  int whole[6] = { 0, -1, 0, -1, 0, -1 };
  if (info->Has(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT()))
  {
    info->Get(vtkStreamingDemandDrivenPipeline::WHOLE_EXTENT(), whole);
  }
  auto* executive = vtkDemandDrivenPipeline::SafeDownCast(source->GetExecutive());
  vtkMTimeType pipelineTime = 0;
  if (executive != nullptr)
  {
    executive->UpdatePipelineMTime();
    pipelineTime = executive->GetPipelineMTime();
  }
  if (stream.Source != source || stream.SourcePort != sourcePort ||
    !std::equal(whole, whole + 6, stream.WholeExtent) || stream.PipelineTime != pipelineTime)
  {
    stream.Source = source;
    stream.SourcePort = sourcePort;
    std::copy_n(whole, 6, stream.WholeExtent);
    stream.PipelineTime = pipelineTime;
    stream.Scalars = nullptr;
    stream.Refused = false;
  }

  if (!this->WantsStreaming(port, info))
  {
    return false;
  }
  if (stream.Scalars == nullptr)
  {
    // The shell starts its extent at zero, as the input clones the mapper renders from do, with
    // the origin moved to where the whole extent actually begins.
    double spacing[3] = { 1.0, 1.0, 1.0 };
    double origin[3] = { 0.0, 0.0, 0.0 };
    double direction[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    if (info->Has(vtkDataObject::SPACING()))
    {
      info->Get(vtkDataObject::SPACING(), spacing);
    }
    if (info->Has(vtkDataObject::ORIGIN()))
    {
      info->Get(vtkDataObject::ORIGIN(), origin);
    }
    if (info->Has(vtkDataObject::DIRECTION()))
    {
      info->Get(vtkDataObject::DIRECTION(), direction);
    }
    vtkImageData* shell = stream.Shell;
    shell->SetDimensions(whole[1] - whole[0] + 1, whole[3] - whole[2] + 1, whole[5] - whole[4] + 1);
    shell->SetSpacing(spacing);
    shell->SetDirectionMatrix(direction);
    shell->SetOrigin(origin);
    double start[3];
    const double index[3] = { static_cast<double>(whole[0]), static_cast<double>(whole[2]),
      static_cast<double>(whole[4]) };
    shell->TransformContinuousIndexToPhysicalPoint(index, start);
    shell->SetOrigin(start);
    shell->Modified();

    // One voxel is enough to see which array the mapper will take and how it is stored.
    const int corner[6] = { whole[0], whole[0], whole[2], whole[2], whole[4], whole[4] };
    vtkImageData* probe = Input::ReadExtent(source, sourcePort, corner);
    int cellFlag = 0;
    vtkDataArray* scalars = probe == nullptr
      ? nullptr
      : vtkAbstractMapper::GetScalars(probe, this->Self->GetScalarMode(),
          this->Self->GetArrayAccessMode(), this->Self->GetArrayId(), this->Self->GetArrayName(),
          cellFlag);
    // Cell data and ghost arrays are not streamed: both are defined against a whole grid.
    if (scalars == nullptr || cellFlag != 0 || probe->GetPointGhostArray() != nullptr ||
      probe->GetCellGhostArray() != nullptr)
    {
      stream.Refused = true;
      return false;
    }
    stream.Scalars = vtkSmartPointer<vtkDataArray>::Take(scalars->NewInstance());
    stream.Scalars->SetNumberOfComponents(scalars->GetNumberOfComponents());
    stream.Scalars->SetName(scalars->GetName());

    stream.HasRange = false;
    vtkInformation* field = vtkDataObject::GetActiveFieldInformation(
      info, vtkDataObject::FIELD_ASSOCIATION_POINTS, vtkDataSetAttributes::SCALARS);
    if (field != nullptr && field->Has(vtkDataObject::FIELD_RANGE()))
    {
      const char* published =
        field->Has(vtkDataObject::FIELD_NAME()) ? field->Get(vtkDataObject::FIELD_NAME()) : nullptr;
      const char* read = scalars->GetName();
      if (published == nullptr || read == nullptr || std::strcmp(published, read) == 0)
      {
        field->Get(vtkDataObject::FIELD_RANGE(), stream.Range);
        stream.HasRange = stream.Range[1] > stream.Range[0];
      }
    }
  }

  stream.Active = true;
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastMapper::vtkInternals::CollectInputs(vtkVolume* volume)
{
  this->ActivePorts.clear();

  auto* multiVolume = vtkMultiVolume::SafeDownCast(volume);
  const std::vector<int> ports = this->Self->GetPorts();

  for (int port : ports)
  {
    // A streamed port has no data to hand over, only its shell and the array it will be read as.
    const auto streamed = this->Streams.find(port);
    Stream* stream =
      streamed != this->Streams.end() && streamed->second.Active ? &streamed->second : nullptr;
    auto* image = stream != nullptr
      ? stream->Shell.Get()
      : vtkImageData::SafeDownCast(this->Self->GetTransformedInput(port));
    if (image == nullptr)
    {
      continue;
    }
    // Not always the active point scalars: the mapper may have been pointed at a named array, or
    // at the cell data.
    int cellFlag = 0;
    vtkDataArray* scalars = stream != nullptr
      ? stream->Scalars.Get()
      : vtkAbstractMapper::GetScalars(image, this->Self->GetScalarMode(),
          this->Self->GetArrayAccessMode(), this->Self->GetArrayId(), this->Self->GetArrayName(),
          cellFlag);
    if (scalars == nullptr || cellFlag == 2)
    {
      continue;
    }

    vtkVolume* portVolume = multiVolume != nullptr ? multiVolume->GetVolume(port) : nullptr;
    const auto override = this->PortProperties.find(port);
    vtkVolumeProperty* property =
      override != this->PortProperties.end() ? override->second.Get() : nullptr;
    if (property == nullptr && portVolume != nullptr)
    {
      property = portVolume->GetProperty();
    }
    if (property == nullptr)
    {
      property = volume->GetProperty();
    }
    if (property == nullptr)
    {
      continue;
    }

    // The second axis of a two dimensional transfer function, when the mapper names an array for
    // it. It travels in the second channel of the same bricks rather than in a volume of its own.
    const bool transfer2D = property->GetTransferFunctionMode() == vtkVolumeProperty::TF_2D;
    vtkDataArray* yAxis = nullptr;
    if (transfer2D && this->Self->GetTransfer2DYAxisArray() != nullptr)
    {
      yAxis = image->GetPointData()->GetArray(this->Self->GetTransfer2DYAxisArray());
      if (yAxis == nullptr)
      {
        vtkWarningWithObjectMacro(
          this->Self, << "No array named " << this->Self->GetTransfer2DYAxisArray()
                      << " to give the second axis of the transfer function.");
      }
    }

    const int available = scalars->GetNumberOfComponents();
    const int components = std::min(available, 4);
    bool independent = property->GetIndependentComponents() != 0;
    if (!independent && components != 2 && components != 4)
    {
      independent = true;
    }
    // The intensity blend modes and the acceleration structure look at one component. Independent
    // components pick the one the property weighs most, which is what the OpenGL mapper does.
    int primary = 0;
    if (independent)
    {
      for (int i = 1; i < components; ++i)
      {
        if (property->GetComponentWeight(i) > property->GetComponentWeight(primary))
        {
          primary = i;
        }
      }
    }

    Input& input = this->InputCache[port];
    input.Port = port;
    input.Mapper = this->Self;
    if (input.Streaming != (stream != nullptr))
    {
      input.CellSize = 0;
      input.DataTime = 0;
      input.ColorTable.clear();
    }
    input.Streaming = stream != nullptr;
    if (stream != nullptr)
    {
      input.Source = stream->Source;
      input.SourcePort = stream->SourcePort;
      std::copy_n(stream->WholeExtent, 6, input.WholeExtent);
    }
    input.Data = image;
    vtkImageData* mask = this->Self->GetMaskInput();
    if (input.Mask != mask || input.MaskType != this->Self->GetMaskType() ||
      (mask != nullptr && input.MaskTime < mask->GetMTime()))
    {
      input.CellSize = 0;
      input.DataTime = 0;
    }
    if (input.Scalars != scalars || input.CellData != (cellFlag == 1) ||
      input.NumberOfComponents != components || input.PrimaryComponent != primary ||
      input.YAxisScalars != yAxis || input.Transfer2D != transfer2D)
    {
      // A different array, or a different way of reading it, is a different volume as far as the
      // device is concerned.
      input.CellSize = 0;
      input.DataTime = 0;
      input.ColorTable.clear();
    }
    input.Scalars = scalars;
    input.YAxisScalars = yAxis;
    input.Transfer2D = transfer2D;
    input.CellData = cellFlag == 1;
    input.NumberOfComponents = components;
    input.IndependentComponents = independent;
    input.PrimaryComponent = primary;
    input.Property = property;
    input.WorldMatrix = portVolume != nullptr ? portVolume->GetMatrix() : volume->GetMatrix();
    this->ActivePorts.push_back(port);
  }

  // Let go of the state of ports that are no longer connected.
  for (auto it = this->InputCache.begin(); it != this->InputCache.end();)
  {
    const bool active = std::find(this->ActivePorts.begin(), this->ActivePorts.end(), it->first) !=
      this->ActivePorts.end();
    it = active ? std::next(it) : this->InputCache.erase(it);
  }

  return !this->ActivePorts.empty();
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastMapper::vtkInternals::UpdateVolumeData(Input& input, int cellSize)
{
  vtkDataArray* scalars = input.Scalars;
  if (input.CellSize == cellSize && input.DataTime >= input.Data->GetMTime())
  {
    return;
  }

  // Converted here rather than per brick, so an array in another layout is copied once.
  input.AOSScalars = input.Streaming ? nullptr : scalars->ToAOSDataArray();
  input.AOSYAxisScalars = (input.Streaming || input.YAxisScalars == nullptr)
    ? nullptr
    : input.YAxisScalars->ToAOSDataArray();

  input.Data->GetDimensions(input.Dimensions);
  input.IndexToPhysical->DeepCopy(input.Data->GetIndexToPhysicalMatrix());
  // Placed before the range queries below so that the dimensions are the cell ones when needed.
  if (input.CellData)
  {
    // A cell array has one fewer sample per axis than the points, but still covers the whole
    // grid, so the index to physical transform stays the points' and the sampling shifts half a
    // cell.
    for (int i = 0; i < 3; ++i)
    {
      input.Dimensions[i] = std::max(1, input.Dimensions[i] - 1);
    }
  }
  const int* dimensions = input.Dimensions;
  const vtkIdType count = static_cast<vtkIdType>(dimensions[0]) * dimensions[1] * dimensions[2];
  if (count <= 0)
  {
    return;
  }

  const int available = scalars->GetNumberOfComponents();
  if (available > 4)
  {
    vtkWarningWithObjectMacro(this->Self, << "Input " << input.Port << " has " << available
                                          << " components, only the first four are rendered.");
  }

  // Eight bit data stays eight bit on the device and is scaled back up in the shader. Sixteen bit
  // integers stay sixteen bit, below. Everything else becomes single precision float, which is
  // exact for the types that fit.
  input.BytePool = scalars->GetDataType() == VTK_UNSIGNED_CHAR &&
    (input.YAxisScalars == nullptr || input.YAxisScalars->GetDataType() == VTK_UNSIGNED_CHAR);
  input.ValueScale = input.BytePool ? 255.0f : 1.0f;
  input.ValueBias = 0.0f;
  // A second axis array takes the channel a second component would have taken.
  input.PoolChannels = (input.NumberOfComponents > 1 || input.YAxisScalars != nullptr) ? 4 : 1;
  // A single component of sixteen bit integers goes as its two bytes: half of what a float
  // takes to send and to keep. The environment variable puts it back in the float pool, for a
  // device whose filtering of bytes turns out too coarse to rebuild the integer from.
  input.SignedShortPool = scalars->GetDataType() == VTK_SHORT;
  input.ShortPool = input.PoolChannels == 1 &&
    (input.SignedShortPool || scalars->GetDataType() == VTK_UNSIGNED_SHORT) &&
    std::getenv("VTK_WEBGPU_VOLUME_NO_SHORT_POOL") == nullptr;
  if (input.ShortPool && input.SignedShortPool)
  {
    input.ValueBias = -32768.0f;
  }
  input.RangeFromFunctions = false;
  if (input.Streaming)
  {
    // Finding the range of a streamed volume would mean reading all of it, which is what
    // streaming is there to avoid, so it is taken from the source or, failing that, from the
    // transfer functions themselves.
    const Stream& stream = this->Streams[input.Port];
    for (int component = 0; component < 4; ++component)
    {
      input.DataRange[component][0] = stream.Range[0];
      input.DataRange[component][1] = stream.Range[1];
    }
    input.RangeFromFunctions = !stream.HasRange;
    if (input.RangeFromFunctions)
    {
      vtkWarningWithObjectMacro(this->Self,
        << "Input " << input.Port << " is streamed and its source publishes no scalar range, so "
        << "the transfer functions are mapped over their own range. Publish "
        << "vtkDataObject::FIELD_RANGE() from the source to map them over the data's.");
    }
  }

  input.CellSize = cellSize;
  for (int i = 0; i < 3; ++i)
  {
    input.CellDimensions[i] = std::max(1, (dimensions[i] - 1) / cellSize + 1);
  }

  if (input.Streaming)
  {
    // Nothing is known of a cell until the brick holding it is read. An unknown cell is marked by
    // a minimum above its maximum and counts as holding everything, so it is never skipped.
    const std::size_t cells = static_cast<std::size_t>(input.CellDimensions[0]) *
      input.CellDimensions[1] * input.CellDimensions[2];
    for (int component = 0; component < input.NumberOfComponents; ++component)
    {
      input.CellMinimum[component].assign(cells, std::numeric_limits<float>::max());
      input.CellMaximum[component].assign(cells, std::numeric_limits<float>::lowest());
    }
    input.PendingCells.clear();
    input.Hidden.clear();
    input.MaskHidesNeighbours = false;
    input.MaximumLabel = 0;
  }
  else
  {
    void* source = input.AOSScalars->GetVoidPointer(0); // NOLINT(bugprone-unsafe-functions)
    // Every component is measured, because a region that one component maps to nothing may be
    // exactly where another one carries what there is to see.
    for (int component = 0; component < input.NumberOfComponents; ++component)
    {
      const int read = std::min(component, available - 1);
      switch (scalars->GetDataType())
      {
        vtkTemplateMacro(MeasureCells(static_cast<const VTK_TT*>(source), available, read,
          dimensions, cellSize, input.CellDimensions, input.CellMinimum[component],
          input.CellMaximum[component], input.DataRange[component]));
        default:
          vtkErrorWithObjectMacro(
            this->Self, << "Unsupported scalar type on input " << input.Port << ".");
          input.CellSize = 0;
          return;
      }
    }

    // Measuring the cells read every voxel, so the range of the data came with them and the
    // array is not walked a second time to find it. A component that is not rendered has no
    // cells; it has the range of the array's component of that number, or of its last one.
    for (int component = 0; component < 4; ++component)
    {
      const int read = std::min(component, available - 1);
      double* range = input.DataRange[component];
      if (component >= input.NumberOfComponents && read < input.NumberOfComponents)
      {
        range[0] = input.DataRange[read][0];
        range[1] = input.DataRange[read][1];
      }
      // Nothing compares in an array of nothing but NaN, which is left to the array to describe.
      if (component >= input.NumberOfComponents ? read >= input.NumberOfComponents
                                                : range[0] > range[1])
      {
        scalars->GetRange(range, read);
      }
    }
    if (input.YAxisScalars != nullptr)
    {
      input.YAxisScalars->GetRange(input.DataRange[1], 0);
    }

    this->UpdateHiddenVoxels(input);
  }

  input.Mask = this->Self->GetMaskInput();
  input.MaskType = this->Self->GetMaskType();
  input.MaskTime = input.Mask != nullptr ? input.Mask->GetMTime() : 0;
  input.DataTime = input.Data->GetMTime();
  // The cells were measured again, so their classification is stale.
  input.TransferFunctionTime = 0;
  input.ContentTime.Modified();
  input.BrickTime.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastMapper::vtkInternals::UpdateHiddenVoxels(Input& input)
{
  input.Hidden.clear();
  input.MaskHidesNeighbours = false;
  input.MaximumLabel = 0;

  const vtkIdType count =
    static_cast<vtkIdType>(input.Dimensions[0]) * input.Dimensions[1] * input.Dimensions[2];
  if (count <= 0)
  {
    return;
  }

  // A binary mask cuts exactly where it says and does not take its neighbours with it. A label map
  // instead names, per voxel, which transfer functions to draw it with, so it hides nothing.
  vtkImageData* mask = this->Self->GetMaskInput();
  if (mask != nullptr)
  {
    const bool binary = this->Self->GetMaskType() == vtkGPUVolumeRayCastMapper::BinaryMaskType;
    vtkDataArray* values = mask->GetPointData()->GetScalars();
    int maskDimensions[3];
    mask->GetDimensions(maskDimensions);
    if (values != nullptr && maskDimensions[0] == input.Dimensions[0] &&
      maskDimensions[1] == input.Dimensions[1] && maskDimensions[2] == input.Dimensions[2])
    {
      input.Hidden.assign(static_cast<std::size_t>(count) * 2, 0);
      for (vtkIdType i = 0; i < count; ++i)
      {
        const double value = values->GetComponent(i, 0);
        if (binary)
        {
          input.Hidden[i * 2] = value == 0.0 ? 255 : 0;
        }
        else
        {
          // Labels ride in a byte, and one that does not fit is one no transfer function was
          // ever going to be found for.
          const int label = static_cast<int>(value);
          if (label > 0 && label < 256)
          {
            input.Hidden[i * 2 + 1] = static_cast<unsigned char>(label);
            input.MaximumLabel = std::max(input.MaximumLabel, label);
          }
        }
      }
    }
    else if (values != nullptr)
    {
      vtkWarningWithObjectMacro(this->Self,
        << "The mask has to have the same dimensions as the volume it masks. Ignoring it.");
    }
  }

  // Ghosted and blanked voxels are not data at all, so anything that interpolates through one is
  // wrong and has to go with it.
  vtkUnsignedCharArray* pointGhosts = input.Data->GetPointGhostArray();
  vtkUnsignedCharArray* cellGhosts = input.Data->GetCellGhostArray();
  if (pointGhosts == nullptr && cellGhosts == nullptr)
  {
    return;
  }
  // A ghosted cell is the sample itself when the array lives on the cells, so it takes nothing
  // else with it; a ghosted point is one corner of the cells around it, and those go too.
  input.MaskHidesNeighbours = !input.CellData;
  if (input.Hidden.empty())
  {
    input.Hidden.assign(static_cast<std::size_t>(count) * 2, 0);
  }

  if (input.CellData)
  {
    // The samples are the cells, so only the cell ghosts have anything to say about them.
    if (cellGhosts != nullptr && cellGhosts->GetNumberOfTuples() >= count)
    {
      for (vtkIdType i = 0; i < count; ++i)
      {
        input.Hidden[i * 2] |= cellGhosts->GetValue(i) != 0 ? 255 : 0;
      }
    }
    return;
  }

  if (pointGhosts != nullptr && pointGhosts->GetNumberOfTuples() >= count)
  {
    for (vtkIdType i = 0; i < count; ++i)
    {
      input.Hidden[i * 2] |= pointGhosts->GetValue(i) != 0 ? 255 : 0;
    }
  }
  if (cellGhosts != nullptr)
  {
    // A ghosted cell is recorded at its lowest corner, as the OpenGL mapper records it, and the
    // neighbour rule then hides the samples around that corner. Marking all eight corners would
    // erode a second voxel off every boundary on top of that.
    const int* dims = input.Dimensions;
    const int cells[3] = { std::max(dims[0] - 1, 1), std::max(dims[1] - 1, 1),
      std::max(dims[2] - 1, 1) };
    const vtkIdType cellCount = std::min<vtkIdType>(
      cellGhosts->GetNumberOfTuples(), static_cast<vtkIdType>(cells[0]) * cells[1] * cells[2]);
    for (vtkIdType cell = 0; cell < cellCount; ++cell)
    {
      if (cellGhosts->GetValue(cell) == 0)
      {
        continue;
      }
      const vtkIdType x = cell % cells[0];
      const vtkIdType y = (cell / cells[0]) % cells[1];
      const vtkIdType z = cell / (static_cast<vtkIdType>(cells[0]) * cells[1]);
      input.Hidden[((z * dims[1] + y) * dims[0] + x) * 2] = 255;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastMapper::vtkInternals::UpdateTransferFunctions(Input& input)
{
  vtkVolumeProperty* property = input.Property;
  if (!input.ColorTable.empty() && input.TransferFunctionTime >= property->GetMTime())
  {
    return;
  }

  const int components = input.NumberOfComponents;
  // Only independent components have transfer functions of their own. Dependent ones describe
  // one colour between them, and only the first set is consulted.
  const int tables = input.IndependentComponents ? components : 1;

  input.ColorTable.assign(static_cast<std::size_t>(TableSize) * 4 * components, 0);
  input.OpacityTable.assign(static_cast<std::size_t>(TableSize) * 4 * components, 0);
  input.GradientTable.assign(static_cast<std::size_t>(TableSize) * 4 * components, 0);

  for (int component = 0; component < components; ++component)
  {
    const int table = std::min(component, tables - 1);
    const std::size_t base = static_cast<std::size_t>(component) * TableSize * 4;

    vtkColorTransferFunction* rgb =
      property->GetColorChannels(table) == 1 ? nullptr : property->GetRGBTransferFunction(table);
    vtkPiecewiseFunction* gray =
      property->GetColorChannels(table) == 1 ? property->GetGrayTransferFunction(table) : nullptr;
    vtkPiecewiseFunction* scalarOpacity = property->GetScalarOpacity(table);
    // Asking for the function creates it, so only ask a property that has one.
    vtkPiecewiseFunction* gradientOpacity =
      property->HasGradientOpacity(table) && property->GetDisableGradientOpacity(table) == 0
      ? property->GetGradientOpacity(table)
      : nullptr;

    // Every table is indexed by where the sample sits in the data range, so that is what they are
    // tabulated over. SCALAR, the default, reads the function at the data value; NATIVE reads it at
    // the same fraction of the function's own range.
    double data[2] = { input.DataRange[component][0], input.DataRange[component][1] };
    if (input.RangeFromFunctions && scalarOpacity != nullptr)
    {
      scalarOpacity->GetRange(data);
      input.DataRange[component][0] = data[0];
      input.DataRange[component][1] = data[1];
    }
    if (data[1] <= data[0])
    {
      data[1] = data[0] + 1.0;
    }
    input.ScalarRange[component][0] = data[0];
    input.ScalarRange[component][1] = data[1];

    const auto domain = [&data](
                          vtkObject* function, const double* native, int rangeType, double out[2])
    {
      if (function == nullptr || rangeType == vtkGPUVolumeRayCastMapper::SCALAR ||
        native[1] <= native[0])
      {
        out[0] = data[0];
        out[1] = data[1];
      }
      else
      {
        out[0] = native[0];
        out[1] = native[1];
      }
    };

    double colorDomain[2];
    double opacityDomain[2];
    double gradientDomain[2];
    const double* colorNative =
      rgb != nullptr ? rgb->GetRange() : (gray != nullptr ? gray->GetRange() : data);
    domain(rgb != nullptr ? static_cast<vtkObject*>(rgb) : static_cast<vtkObject*>(gray),
      colorNative, this->Self->GetColorRangeType(), colorDomain);
    domain(scalarOpacity, scalarOpacity != nullptr ? scalarOpacity->GetRange() : data,
      this->Self->GetScalarOpacityRangeType(), opacityDomain);
    domain(gradientOpacity, gradientOpacity != nullptr ? gradientOpacity->GetRange() : data,
      this->Self->GetGradientOpacityRangeType(), gradientDomain);

    for (int i = 0; i < TableSize; ++i)
    {
      const double fraction = static_cast<double>(i) / (TableSize - 1);

      double rgbValue[3] = { 1.0, 1.0, 1.0 };
      const double colorAt = colorDomain[0] + fraction * (colorDomain[1] - colorDomain[0]);
      if (rgb != nullptr)
      {
        rgb->GetColor(colorAt, rgbValue);
      }
      else if (gray != nullptr)
      {
        const double level = gray->GetValue(colorAt);
        rgbValue[0] = rgbValue[1] = rgbValue[2] = level;
      }
      input.ColorTable[base + i * 4 + 0] = PackHalf(static_cast<float>(rgbValue[0]));
      input.ColorTable[base + i * 4 + 1] = PackHalf(static_cast<float>(rgbValue[1]));
      input.ColorTable[base + i * 4 + 2] = PackHalf(static_cast<float>(rgbValue[2]));
      input.ColorTable[base + i * 4 + 3] = PackHalf(1.0f);

      const double opacityAt = opacityDomain[0] + fraction * (opacityDomain[1] - opacityDomain[0]);
      const float alpha =
        scalarOpacity != nullptr ? static_cast<float>(scalarOpacity->GetValue(opacityAt)) : 1.0f;
      input.OpacityCurve[component][i] = std::clamp(alpha, 0.0f, 1.0f);
      input.OpacityTable[base + i * 4 + 0] = PackHalf(alpha);
      input.OpacityTable[base + i * 4 + 3] = PackHalf(1.0f);
    }

    // The gradient magnitude is measured against a quarter of the data range, which is the scale
    // vtkVolumeShaderComposer settles on for want of knowing what gradients the data can produce.
    input.GradientRange[component][0] = 0.0;
    input.GradientRange[component][1] = 0.25 * (data[1] - data[0]);

    // The table follows the same scale: it starts at no gradient at all and runs to that quarter.
    double gradientRange[2] = { 0.0, 0.25 * (gradientDomain[1] - gradientDomain[0]) };
    const double gradientStep = (gradientRange[1] - gradientRange[0]) / (TableSize - 1);
    for (int i = 0; i < TableSize; ++i)
    {
      const float value = gradientOpacity != nullptr
        ? static_cast<float>(gradientOpacity->GetValue(gradientRange[0] + i * gradientStep))
        : 1.0f;
      input.GradientTable[base + i * 4 + 0] = PackHalf(value);
      input.GradientTable[base + i * 4 + 3] = PackHalf(1.0f);
    }
  }

  // The second axis array is not a component and so has no tables of its own, but it is still
  // normalized by its own range before it indexes the function.
  if (input.YAxisScalars != nullptr)
  {
    input.ScalarRange[1][0] = input.DataRange[1][0];
    input.ScalarRange[1][1] = input.DataRange[1][1];
    if (input.ScalarRange[1][1] <= input.ScalarRange[1][0])
    {
      input.ScalarRange[1][1] = input.ScalarRange[1][0] + 1.0;
    }
  }

  // A two dimensional transfer function replaces the colour and opacity tables above, indexed by
  // the data range along one axis and by gradient magnitude, or a second array, along the other.
  input.Transfer2DTable.clear();
  if (input.Transfer2D)
  {
    constexpr int size = vtkWebGPUVolumeTransferFunction2DSize;
    input.Transfer2DTable.assign(static_cast<std::size_t>(size) * size * 4 * components, 0);
    for (int component = 0; component < components; ++component)
    {
      vtkImageData* function =
        property->GetTransferFunction2D(input.IndependentComponents ? component : 0);
      if (function == nullptr)
      {
        continue;
      }
      // The function is drawn into an image that does not always name its colours as the active
      // scalars, so fall back to whatever array it does have.
      vtkDataArray* texels = function->GetPointData()->GetScalars();
      if (texels == nullptr && function->GetPointData()->GetNumberOfArrays() > 0)
      {
        texels = function->GetPointData()->GetArray(0);
      }
      if (texels == nullptr)
      {
        vtkWarningWithObjectMacro(this->Self, << "The two dimensional transfer function of input "
                                              << input.Port << " has no values in it.");
        continue;
      }
      int dimensions[3];
      function->GetDimensions(dimensions);
      if (dimensions[0] < 1 || dimensions[1] < 1)
      {
        continue;
      }
      const std::size_t base = static_cast<std::size_t>(component) * size * size * 4;
      const int channels = texels->GetNumberOfComponents();
      // A two dimensional function leaves the one dimensional opacity function unused, so the
      // envelope of the largest opacity over the second axis stands in for it.
      std::vector<float> envelope(static_cast<std::size_t>(size), 0.0f);
      for (int y = 0; y < size; ++y)
      {
        // Nearest resampling onto a fixed grid, which is what the function is drawn on anyway.
        const int sy =
          std::clamp(static_cast<int>(std::lround(y * (dimensions[1] - 1.0) / (size - 1.0))), 0,
            dimensions[1] - 1);
        for (int x = 0; x < size; ++x)
        {
          const int sx =
            std::clamp(static_cast<int>(std::lround(x * (dimensions[0] - 1.0) / (size - 1.0))), 0,
              dimensions[0] - 1);
          const vtkIdType tuple = static_cast<vtkIdType>(sy) * dimensions[0] + sx;
          const std::size_t out = base + (static_cast<std::size_t>(y) * size + x) * 4;
          for (int c = 0; c < 4; ++c)
          {
            const double value = c < channels ? texels->GetComponent(tuple, c) : 1.0;
            input.Transfer2DTable[out + c] = PackHalf(static_cast<float>(value));
          }
          const float alpha =
            channels > 3 ? static_cast<float>(texels->GetComponent(tuple, 3)) : 1.0f;
          envelope[x] = std::max(envelope[x], std::clamp(alpha, 0.0f, 1.0f));
        }
      }
      // The envelope is measured on the function's own grid, which is coarser than the table it
      // stands in for and is filtered when it is read: a sample takes something of the two
      // columns either side of it. An entry of the table is asked about samples up to an entry
      // away, so it is given the most of every column those samples can reach.
      for (int i = 0; i < TableSize; ++i)
      {
        const double low = (i - 0.5) / TableSize * size - 0.5;
        const double high = (i + 1.5) / TableSize * size - 0.5;
        const int first = std::clamp(static_cast<int>(std::floor(low)), 0, size - 1);
        const int last = std::clamp(static_cast<int>(std::ceil(high)), first, size - 1);
        input.OpacityCurve[component][i] =
          *std::max_element(envelope.begin() + first, envelope.begin() + last + 1);
      }
    }
  }

  // A label map names transfer functions per label, and a label naming none is drawn with the
  // volume's. One row per label, indexed by the label itself, so labels may be sparse.
  input.LabelTable.clear();
  // The most any label makes of each scalar, which the cells have to be held against as well:
  // a label can show what the volume's own function hides.
  std::vector<float> labelEnvelope;
  if (input.MaximumLabel > 0)
  {
    labelEnvelope.assign(static_cast<std::size_t>(TableSize), 0.0f);
    const int rows = input.MaximumLabel + 1;
    input.LabelTable.assign(static_cast<std::size_t>(TableSize) * rows * 4, 0);
    vtkColorTransferFunction* baseRgb =
      property->GetColorChannels(0) == 1 ? nullptr : property->GetRGBTransferFunction(0);
    vtkPiecewiseFunction* baseGray =
      property->GetColorChannels(0) == 1 ? property->GetGrayTransferFunction(0) : nullptr;
    vtkPiecewiseFunction* baseOpacity = property->GetScalarOpacity(0);
    const double* range = input.ScalarRange[0];

    for (int label = 1; label < rows; ++label)
    {
      vtkColorTransferFunction* rgb = property->GetLabelColor(label);
      vtkPiecewiseFunction* opacity = property->GetLabelScalarOpacity(label);
      std::vector<float> colors(static_cast<std::size_t>(TableSize) * 3, 0.0f);
      std::vector<float> alphas(static_cast<std::size_t>(TableSize), 0.0f);
      if (rgb != nullptr)
      {
        rgb->GetTable(range[0], range[1], TableSize, colors.data());
      }
      else if (baseRgb != nullptr)
      {
        baseRgb->GetTable(range[0], range[1], TableSize, colors.data());
      }
      else if (baseGray != nullptr)
      {
        std::vector<float> gray(static_cast<std::size_t>(TableSize), 0.0f);
        baseGray->GetTable(range[0], range[1], TableSize, gray.data());
        for (int i = 0; i < TableSize; ++i)
        {
          colors[i * 3] = colors[i * 3 + 1] = colors[i * 3 + 2] = gray[i];
        }
      }
      (opacity != nullptr ? opacity : baseOpacity)
        ->GetTable(range[0], range[1], TableSize, alphas.data());

      const std::size_t base = static_cast<std::size_t>(label) * TableSize * 4;
      for (int i = 0; i < TableSize; ++i)
      {
        input.LabelTable[base + i * 4 + 0] = PackHalf(colors[i * 3]);
        input.LabelTable[base + i * 4 + 1] = PackHalf(colors[i * 3 + 1]);
        input.LabelTable[base + i * 4 + 2] = PackHalf(colors[i * 3 + 2]);
        input.LabelTable[base + i * 4 + 3] = PackHalf(alphas[i]);
        labelEnvelope[i] = std::max(labelEnvelope[i], std::clamp(alphas[i], 0.0f, 1.0f));
      }
    }
  }

  input.TransferFunctionTime = property->GetMTime();

  // What the cells are held against: every opacity function when the components are independent,
  // and that of the last component alone when they describe one colour between them, since it is
  // the one that carries the opacity and its table is laid over its own range.
  const int functions = input.IndependentComponents ? input.NumberOfComponents : 1;
  input.OpacityExtremes.resize(functions * vtkWebGPUVolumeOpacityExtremes::Size);
  for (int function = 0; function < functions; ++function)
  {
    const int component = input.IndependentComponents ? function : input.NumberOfComponents - 1;
    std::array<float, TableSize> curve = input.OpacityCurve[component];
    if (!labelEnvelope.empty())
    {
      // The labels' functions are laid over the range of the first component. Held against any
      // other, all that can be said is that no label makes more of a scalar than the most it
      // makes of any.
      const float most = *std::max_element(labelEnvelope.begin(), labelEnvelope.end());
      for (int i = 0; i < TableSize; ++i)
      {
        curve[i] = std::max(curve[i], component == 0 ? labelEnvelope[i] : most);
      }
    }
    vtkWebGPUVolumeOpacityExtremes::Build(
      curve.data(), input.OpacityExtremes.data() + function * vtkWebGPUVolumeOpacityExtremes::Size);
  }
  input.ContentTime.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastMapper::vtkInternals::SyncDeviceResources(
  vtkWebGPURenderWindow* vtkNotUsed(window), vtkWebGPUVolumeRayCastCoordinator* coordinator,
  vtkVolume* volume)
{
  if (coordinator == nullptr || !this->CollectInputs(volume))
  {
    return;
  }

  for (int port : this->ActivePorts)
  {
    Input& input = this->InputCache[port];
    this->UpdateVolumeData(input, this->Self->GetBrickSize());
    if (input.CellSize <= 0)
    {
      continue;
    }
    this->UpdateTransferFunctions(input);
    if (!input.PendingCells.empty())
    {
      // Bricks of a streamed volume were read since the last frame, and their cells with them.
      input.PendingCells.clear();
      input.CellsTime.Modified();
    }

    vtkWebGPUVolumeRayCastContribution contribution;
    contribution.Mapper = this->Self;
    contribution.Volume = volume;
    contribution.Port = port;
    contribution.Data = input.Data;
    contribution.IndexToPhysical = input.IndexToPhysical;
    contribution.Property = input.Property;
    contribution.WorldMatrix = input.WorldMatrix;
    contribution.ClippingPlanes = this->Self->GetClippingPlanes();
    contribution.BrickSource = &input;
    contribution.BytePool = input.BytePool;
    contribution.ShortPool = input.ShortPool;
    contribution.PoolChannels = input.PoolChannels;
    contribution.CellData = input.CellData;
    contribution.HasMask = !input.Hidden.empty();
    contribution.MaskHidesNeighbours = input.MaskHidesNeighbours;
    contribution.MaximumLabel = input.LabelTable.empty() ? 0 : input.MaximumLabel;
    contribution.MaskBlendFactor = this->Self->GetMaskBlendFactor();
    contribution.LabelTable = &input.LabelTable;
    std::copy_n(input.Dimensions, 3, contribution.Dimensions);
    contribution.ValueScale = input.ValueScale;
    contribution.ValueBias = input.ValueBias;
    contribution.NumberOfComponents = input.NumberOfComponents;
    contribution.IndependentComponents = input.IndependentComponents;
    contribution.PrimaryComponent = input.PrimaryComponent;
    for (int component = 0; component < 4; ++component)
    {
      std::copy_n(input.ScalarRange[component], 2, contribution.ScalarRange[component]);
      std::copy_n(input.GradientRange[component], 2, contribution.GradientRange[component]);
    }
    contribution.CellSize = input.CellSize;
    std::copy_n(input.CellDimensions, 3, contribution.CellDimensions);
    contribution.CellMinimum = input.CellMinimum;
    contribution.CellMaximum = input.CellMaximum;
    contribution.OpacityExtremes = &input.OpacityExtremes;
    contribution.Transfer2D = input.Transfer2D && !input.Transfer2DTable.empty();
    contribution.Transfer2DHasYAxisArray = input.YAxisScalars != nullptr;
    contribution.Transfer2DTable = &input.Transfer2DTable;
    contribution.ColorTable = &input.ColorTable;
    contribution.OpacityTable = &input.OpacityTable;
    contribution.GradientTable = &input.GradientTable;
    contribution.ContentTime = input.ContentTime.GetMTime();
    contribution.BrickTime = input.BrickTime.GetMTime();
    contribution.CellsTime = input.CellsTime.GetMTime();
    contribution.Streaming = input.Streaming;

    if (!coordinator->GetInternals()->Offer(contribution))
    {
      vtkWarningWithObjectMacro(
        this->Self, << "Only " << vtkWebGPUVolumeRayCastCoordinator::MaximumNumberOfVolumes
                    << " volumes can be ray cast together, the rest are not drawn.");
      break;
    }
  }
}

VTK_ABI_NAMESPACE_END
