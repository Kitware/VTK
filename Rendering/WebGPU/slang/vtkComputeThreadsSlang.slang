// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The threads of a computed buffer's dispatch (vtkWebGPUShaderProperty::SetSlangComputedBuffer),
// for its compute entry point to import:
//
//   import vtk_compute;
//
//   [shader("compute")]
//   [numthreads(64, 1, 1)]
//   void fill(uint3 id : SV_DispatchThreadID)
//   {
//     const uint i = vtkComputeThreadIndex(id);
//     if (i >= vtkComputeThreadCount())
//     {
//       return;
//     }
//     ...
//   }
//
// The dispatch runs whole groups of 64 threads, more than 65535 groups in rows, so its last
// threads can be past the count asked for.
module vtk_compute;

// Bound by VTK: [0] the threads asked for, [1] the threads in a row of the dispatch.
public StructuredBuffer<uint> vtkComputeThreads;

// The threads asked for (numberOfThreads).
public uint vtkComputeThreadCount()
{
  return vtkComputeThreads[0];
}

// The thread's number, from 0, of the dispatch's thread `id` (SV_DispatchThreadID).
public uint vtkComputeThreadIndex(uint3 id)
{
  return id.x + id.y * vtkComputeThreads[1];
}
