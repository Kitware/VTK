// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUSlangDeviceBuffers.h"

#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "vtkArrayDispatch.h"
#include "vtkDataArrayRange.h"
#include "vtkStringFormatter.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <set>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
/// Bytes of a 32-bit array's values, or 0 if it has another type.
std::uint64_t BufferBytes(vtkDataArray* array)
{
  switch (array->GetDataType())
  {
    case VTK_FLOAT:
    case VTK_INT:
    case VTK_UNSIGNED_INT:
      return static_cast<std::uint64_t>(array->GetNumberOfValues()) * 4;
    default:
      return 0;
  }
}

/// The values of an array that does not keep them in one block (an implicit or a struct of
/// arrays), in its own 32-bit type, as a buffer takes them.
struct CopyValues
{
  template <typename ArrayT>
  void operator()(ArrayT* array, std::vector<std::uint32_t>& words)
  {
    using ValueT = vtk::GetAPIType<ArrayT>;
    const auto values = vtk::DataArrayValueRange(array);
    words.resize(values.size());
    std::size_t i = 0;
    for (const auto value : values)
    {
      const ValueT word = static_cast<ValueT>(value);
      std::memcpy(&words[i++], &word, sizeof(word));
    }
  }
};

template <typename ValueT>
void CopyComponents(vtkDataArray* array, std::vector<std::uint32_t>& words)
{
  const int components = std::max(array->GetNumberOfComponents(), 1);
  words.resize(static_cast<std::size_t>(array->GetNumberOfValues()));
  for (std::size_t i = 0; i < words.size(); ++i)
  {
    const ValueT word = static_cast<ValueT>(array->GetComponent(
      static_cast<vtkIdType>(i) / components, static_cast<int>(i % components)));
    std::memcpy(&words[i], &word, sizeof(word));
  }
}

void Upload(vtkWebGPUConfiguration* configuration, WGPUBuffer buffer, vtkDataArray* array,
  std::uint64_t bytes)
{
  if (array->HasStandardMemoryLayout())
  {
    configuration->WriteBuffer(buffer, 0, array->GetVoidPointer(0), bytes, "SlangBufferUpdate");
    return;
  }
  std::vector<std::uint32_t> words;
  using ValueTypes = vtkTypeList::Create<float, int, unsigned int>;
  CopyValues copy;
  if (!vtkArrayDispatch::DispatchByValueType<ValueTypes>::Execute(array, copy, words))
  {
    switch (array->GetDataType())
    {
      case VTK_FLOAT:
        CopyComponents<float>(array, words);
        break;
      case VTK_INT:
        CopyComponents<int>(array, words);
        break;
      default:
        CopyComponents<unsigned int>(array, words);
        break;
    }
  }
  configuration->WriteBuffer(buffer, 0, words.data(), bytes, "SlangBufferUpdate");
}

/// A path's last part: "placed" of "hooks.placed".
std::string LastPart(const std::string& path)
{
  const auto dot = path.rfind('.');
  return dot == std::string::npos ? path : path.substr(dot + 1);
}

int FindComputed(vtkWebGPUShaderProperty* property, const std::string& path)
{
  for (int i = 0; i < property->GetNumberOfSlangComputedBuffers(); ++i)
  {
    if (path == property->GetNthSlangComputedBufferName(i))
    {
      return i;
    }
  }
  return -1;
}

/// The property's buffer paths (arrays and computed) whose last part is `name`.
std::vector<std::string> PathsNamed(vtkWebGPUShaderProperty* property, const std::string& name)
{
  std::vector<std::string> paths;
  for (int i = 0; i < property->GetNumberOfSlangBuffers(); ++i)
  {
    if (LastPart(property->GetNthSlangBufferName(i)) == name)
    {
      paths.emplace_back(property->GetNthSlangBufferName(i));
    }
  }
  for (int i = 0; i < property->GetNumberOfSlangComputedBuffers(); ++i)
  {
    if (LastPart(property->GetNthSlangComputedBufferName(i)) == name)
    {
      paths.emplace_back(property->GetNthSlangComputedBufferName(i));
    }
  }
  return paths;
}

constexpr std::uint64_t GroupSize = 64;
constexpr std::uint64_t MaxGroupsPerDimension = 65535;
}

const vtkWebGPUSlangDeviceBuffers::Entry* vtkWebGPUSlangDeviceBuffers::Acquire(
  vtkWebGPUConfiguration* configuration, vtkWebGPUShaderProperty* property, const std::string& path,
  std::string& problems)
{
  if (!configuration || !property)
  {
    return nullptr;
  }
  WGPUDevice device = configuration->GetDevice();
  if (device != this->Device)
  {
    this->Entries.clear();
    this->Device = device;
  }
  Entry& entry = this->Entries[path];
  vtkDataArray* array = property->GetSlangBuffer(path.c_str());
  if (entry.Computed == (array != nullptr))
  {
    // An array in place of a computed buffer, or the other way round: their buffers'
    // usages differ, and nothing else carries over.
    entry = Entry();
    entry.Computed = array == nullptr;
  }

  if (array)
  {
    const std::uint64_t bytes = BufferBytes(array);
    if (!bytes && array->GetNumberOfValues() > 0)
    {
      problems += "\n  '" + path + "' is a " + array->GetDataTypeAsString() +
        " array; a StructuredBuffer takes float, int or unsigned int values";
      return nullptr;
    }
    // WebGPU binds no empty buffer: at least one word.
    const std::uint64_t size = std::max<std::uint64_t>(bytes, 4);
    if (!entry.Buffer || entry.SizeBytes != size)
    {
      const auto label = "SlangBuffer-" + path;
      entry.Buffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(size,
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
        label.c_str()));
      entry.SizeBytes = size;
      entry.Uploaded = 0;
      entry.Source = nullptr;
    }
    if (bytes && (entry.Source != array || array->GetMTime() > entry.Uploaded))
    {
      Upload(configuration, entry.Buffer.Get(), array, bytes);
      entry.Uploaded = array->GetMTime();
      entry.Generation = this->NextGeneration++;
    }
    entry.Source = array;
    return &entry;
  }

  const int spec = FindComputed(property, path);
  if (spec < 0)
  {
    problems += "\n  '" + path +
      "' is not set with vtkWebGPUShaderProperty::SetSlangBuffer or SetSlangComputedBuffer";
    return nullptr;
  }
  if (entry.Busy)
  {
    problems += "\n  '" + path + "' is computed from itself";
    return nullptr;
  }
  entry.Busy = true;
  const bool computed = this->Compute(configuration, property, path, spec, entry, problems);
  entry.Busy = false;
  return computed ? &entry : nullptr;
}

bool vtkWebGPUSlangDeviceBuffers::Compute(vtkWebGPUConfiguration* configuration,
  vtkWebGPUShaderProperty* property, const std::string& path, int spec, Entry& entry,
  std::string& problems)
{
  const std::string entryPoint = property->GetNthSlangComputedBufferEntryPoint(spec);
  const vtkIdType values = property->GetNthSlangComputedBufferNumberOfValues(spec);
  const vtkIdType threads = property->GetNthSlangComputedBufferNumberOfThreads(spec);
  const std::uint64_t groups =
    (static_cast<std::uint64_t>(std::max<vtkIdType>(threads, 0)) + GroupSize - 1) / GroupSize;
  if (groups > MaxGroupsPerDimension * MaxGroupsPerDimension)
  {
    problems += "\n  '" + path + "' asks too many threads";
    return false;
  }
  const char* module = property->GetSlangModule();
  std::string key =
    entryPoint + '\n' + vtk::to_string(std::hash<std::string>()(module ? module : ""));
  for (int i = 0; i < property->GetNumberOfSlangSearchPaths(); ++i)
  {
    key += '\n';
    key += property->GetNthSlangSearchPath(i);
  }
  const std::uint64_t size =
    std::max<std::uint64_t>(static_cast<std::uint64_t>(std::max<vtkIdType>(values, 0)) * 4, 4);
  WGPUDevice device = configuration->GetDevice();
  bool again = false;

  if (key != entry.Key)
  {
    entry.Key = key;
    entry.Pipeline = nullptr;
    entry.Layouts.clear();
    entry.Inputs.clear();
    entry.Problem.clear();
    std::string wgsl, error;
    std::vector<vtkWebGPUSlangInternals::ComputeBinding> bindings;
    if (!vtkWebGPUSlangInternals::CompileCompute(property, entryPoint, wgsl, bindings, error))
    {
      entry.Problem = error;
    }
    const std::string output = LastPart(path);
    std::map<std::uint32_t, std::vector<WGPUBindGroupLayoutEntry>> layoutEntries;
    for (const auto& binding : bindings)
    {
      if (!entry.Problem.empty())
      {
        break;
      }
      if (!binding.StorageBuffer)
      {
        entry.Problem = "'" + binding.Name + "' of '" + entryPoint +
          "' is not a storage buffer: a compute entry point takes buffers only";
        break;
      }
      Entry::Input input;
      input.Role = binding.Name == output
        ? Entry::Input::RoleType::Output
        : (binding.Name == vtkWebGPUSlangInternals::ComputeThreadsBuffer
              ? Entry::Input::RoleType::Threads
              : Entry::Input::RoleType::Buffer);
      input.Group = binding.Group;
      input.Index = binding.Index;
      input.Name = binding.Name;
      layoutEntries[binding.Group].push_back(
        vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper(binding.Index,
          WGPUShaderStage_Compute,
          input.Role == Entry::Input::RoleType::Output ? WGPUBufferBindingType_Storage
                                                       : WGPUBufferBindingType_ReadOnlyStorage));
      entry.Inputs.push_back(std::move(input));
    }
    if (entry.Problem.empty())
    {
      const std::uint32_t groupCount =
        layoutEntries.empty() ? 0 : layoutEntries.rbegin()->first + 1;
      std::vector<WGPUBindGroupLayout> raw;
      for (std::uint32_t group = 0; group < groupCount; ++group)
      {
        entry.Layouts.push_back(vtkWebGPU::BindGroupLayout::Acquire(
          vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device, layoutEntries[group])));
        raw.push_back(entry.Layouts.back());
      }
      WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
      layoutDescriptor.bindGroupLayoutCount = raw.size();
      layoutDescriptor.bindGroupLayouts = raw.data();
      vtkWebGPU::PipelineLayout layout = vtkWebGPU::PipelineLayout::Acquire(
        wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));
      vtkWebGPU::ShaderModule shaderModule = vtkWebGPU::ShaderModule::Acquire(
        vtkWebGPUShaderModuleInternals::CreateFromWGSL(device, wgsl));
      WGPUComputePipelineDescriptor descriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
      descriptor.compute.entryPoint = vtkWebGPUMakeStringView(entryPoint);
      descriptor.compute.module = shaderModule;
      descriptor.layout = layout;
      const std::string label = "SlangCompute-" + path;
      descriptor.label = vtkWebGPUMakeStringView(label);
      entry.Pipeline =
        vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(device, &descriptor));
    }
    again = true;
  }
  if (!entry.Problem.empty())
  {
    problems += "\n  '" + path + "': " + entry.Problem;
    return false;
  }

  if (!entry.Buffer || entry.SizeBytes != size)
  {
    const auto label = "SlangComputedBuffer-" + path;
    entry.Buffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(
      size, static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage), false, label.c_str()));
    entry.SizeBytes = size;
    again = true;
  }

  // A dispatch's shape: groups of GroupSize threads, in rows of at most
  // MaxGroupsPerDimension groups.
  const std::uint64_t groupsPerRow = std::min(groups, MaxGroupsPerDimension);
  const std::uint64_t rows = groupsPerRow ? (groups + groupsPerRow - 1) / groupsPerRow : 0;
  if (threads != entry.Threads)
  {
    entry.Threads = threads;
    again = true;
  }
  const bool countsThreads = std::any_of(entry.Inputs.begin(), entry.Inputs.end(),
    [](const Entry::Input& input) { return input.Role == Entry::Input::RoleType::Threads; });
  if (countsThreads && (!entry.ThreadsBuffer || again))
  {
    if (!entry.ThreadsBuffer)
    {
      const auto label = "SlangComputeThreads-" + path;
      entry.ThreadsBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(2 * 4,
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
        label.c_str()));
    }
    const std::uint32_t counts[2] = { static_cast<std::uint32_t>(std::max<vtkIdType>(threads, 0)),
      static_cast<std::uint32_t>(groupsPerRow * GroupSize) };
    configuration->WriteBuffer(
      entry.ThreadsBuffer.Get(), 0, counts, sizeof(counts), "SlangComputeThreadsUpdate");
  }

  if (again)
  {
    entry.Stale = true;
  }

  // The inputs, found by name every time (a buffer set after a first try is found), and
  // uploaded or computed first.
  std::vector<std::string> paths;
  std::vector<std::uint64_t> generations;
  std::vector<std::pair<WGPUBuffer, std::uint64_t>> bound;
  for (const auto& input : entry.Inputs)
  {
    if (input.Role == Entry::Input::RoleType::Output)
    {
      bound.emplace_back(entry.Buffer.Get(), entry.SizeBytes);
      continue;
    }
    if (input.Role == Entry::Input::RoleType::Threads)
    {
      bound.emplace_back(entry.ThreadsBuffer.Get(), 2 * 4);
      continue;
    }
    const auto named = PathsNamed(property, input.Name);
    if (named.size() != 1)
    {
      problems += "\n  '" + path + "': '" + input.Name + "' of '" + entryPoint + "' names " +
        (named.empty() ? "no buffer of the property" : "several buffers of the property");
      return false;
    }
    const Entry* source = this->Acquire(configuration, property, named.front(), problems);
    if (!source)
    {
      return false;
    }
    paths.push_back(named.front());
    generations.push_back(source->Generation);
    bound.emplace_back(source->Buffer.Get(), source->SizeBytes);
  }
  if (!entry.Stale && paths == entry.InputPaths && generations == entry.InputGenerations)
  {
    return true;
  }
  entry.InputPaths = paths;
  entry.InputGenerations = generations;

  std::map<std::uint32_t, std::vector<WGPUBindGroupEntry>> groupEntries;
  for (std::size_t i = 0; i < entry.Inputs.size(); ++i)
  {
    groupEntries[entry.Inputs[i].Group].push_back(
      vtkWebGPUBindGroupInternals::BindingInitializationHelper(
        entry.Inputs[i].Index, bound[i].first, 0, bound[i].second)
        .GetAsBinding());
  }
  std::vector<vtkWebGPU::BindGroup> bindGroups;
  for (std::uint32_t group = 0; group < entry.Layouts.size(); ++group)
  {
    bindGroups.push_back(vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(
      device, entry.Layouts[group], groupEntries[group], "SlangCompute-" + path)));
  }
  WGPUCommandEncoderDescriptor encoderDescriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  vtkWebGPU::CommandEncoder encoder =
    vtkWebGPU::CommandEncoder::Acquire(wgpuDeviceCreateCommandEncoder(device, &encoderDescriptor));
  {
    WGPUComputePassDescriptor passDescriptor = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    vtkWebGPU::ComputePassEncoder pass = vtkWebGPU::ComputePassEncoder::Acquire(
      wgpuCommandEncoderBeginComputePass(encoder, &passDescriptor));
    wgpuComputePassEncoderSetPipeline(pass, entry.Pipeline);
    for (std::uint32_t group = 0; group < bindGroups.size(); ++group)
    {
      wgpuComputePassEncoderSetBindGroup(pass, group, bindGroups[group], 0, nullptr);
    }
    if (groups > 0)
    {
      wgpuComputePassEncoderDispatchWorkgroups(
        pass, static_cast<std::uint32_t>(groupsPerRow), static_cast<std::uint32_t>(rows), 1);
    }
    wgpuComputePassEncoderEnd(pass);
  }
  vtkWebGPU::CommandBuffer commands =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(encoder, nullptr));
  vtkWebGPU::Queue queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(device));
  WGPUCommandBuffer raw = commands;
  wgpuQueueSubmit(queue, 1, &raw);
  entry.Stale = false;
  entry.Generation = this->NextGeneration++;
  ++this->Computations;
  return true;
}

VTK_ABI_NAMESPACE_END
