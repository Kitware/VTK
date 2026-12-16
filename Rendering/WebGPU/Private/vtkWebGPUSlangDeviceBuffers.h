// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUSlangDeviceBuffers_h
#define vtkWebGPUSlangDeviceBuffers_h

#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkDataArray.h"
#include "vtkSmartPointer.h"
#include "vtkType.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkWebGPUConfiguration;
class vtkWebGPUShaderProperty;

/**
 * The device side of a vtkWebGPUShaderProperty's Slang buffers, held by the property and
 * shared by every pipeline that draws with it: the arrays of SetSlangBuffer uploaded once
 * per change, and the computed buffers of SetSlangComputedBuffer filled by their compute
 * entry points once per change of an input (not per pipeline, not per frame).
 */
class VTKRENDERINGWEBGPU_NO_EXPORT vtkWebGPUSlangDeviceBuffers
{
public:
  struct Entry
  {
    vtkWebGPU::Buffer Buffer;
    std::uint64_t SizeBytes = 0;
    /// The contents' version: a new one at every upload or computation.
    std::uint64_t Generation = 0;
    /// Whether the buffer is computed (storage only) rather than an array's (written by
    /// the host): a path that changes from one to the other starts a new entry.
    bool Computed = false;

    // An array's.
    vtkSmartPointer<vtkDataArray> Source;
    vtkMTimeType Uploaded = 0;

    // A computed buffer's.
    std::string Key;
    vtkWebGPU::ComputePipeline Pipeline;
    std::vector<vtkWebGPU::BindGroupLayout> Layouts;
    struct Input
    {
      enum class RoleType
      {
        Output,  // the buffer computed
        Threads, // vtk_compute's thread count
        Buffer   // a buffer of the property, by name
      };
      RoleType Role = RoleType::Output;
      std::uint32_t Group = 0;
      std::uint32_t Index = 0;
      std::string Name;
    };
    std::vector<Input> Inputs;
    /// The property's buffers the inputs were found as at the last computation.
    std::vector<std::string> InputPaths;
    std::vector<std::uint64_t> InputGenerations;
    /// The thread count of the last computation (-1: none yet).
    vtkIdType Threads = -1;
    /// Whether the buffer must be computed again: set when what it is computed with
    /// changes, cleared once a computation is submitted. An input that is missing then
    /// returns before the computation, which keeps it set.
    bool Stale = true;
    /// vtk_compute's buffer: the thread count and the threads per row.
    vtkWebGPU::Buffer ThreadsBuffer;
    /// What stops the entry point from compiling into a pipeline, until the module or the
    /// entry point changes. A missing input is not kept here: it is looked for every time.
    std::string Problem;
    bool Busy = false;
  };

  /**
   * The device buffer of the property's buffer `path`: uploaded if its array changed,
   * computed again if one of its inputs did. Nullptr, with a line added to `problems`,
   * if it cannot be had.
   */
  const Entry* Acquire(vtkWebGPUConfiguration* configuration, vtkWebGPUShaderProperty* property,
    const std::string& path, std::string& problems);

  /// The number of computations so far (for tests and timings).
  std::uint64_t GetNumberOfComputations() const { return this->Computations; }

private:
  bool Compute(vtkWebGPUConfiguration* configuration, vtkWebGPUShaderProperty* property,
    const std::string& path, int spec, Entry& entry, std::string& problems);

  WGPUDevice Device = nullptr;
  std::map<std::string, Entry> Entries;
  std::uint64_t NextGeneration = 1;
  std::uint64_t Computations = 0;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUSlangDeviceBuffers.h
