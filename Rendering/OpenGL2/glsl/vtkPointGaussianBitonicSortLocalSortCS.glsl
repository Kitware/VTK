#version 430

// SPDX-FileCopyrightText: Copyright (c) F3D contributors
// SPDX-FileCopyrightText: Copyright (c) Tim Gfrerer
// SPDX-License-Identifier: BSD-3-Clause AND MIT
// Adapted from F3D and https://github.com/tgfrerer/island.
// See F3D_LICENSE.txt and vtkPointGaussianBitonicSortFunctions.glsl.

//VTK::BitonicDefines::Dec

layout(local_size_x = WorkgroupSize) in;
layout(std430) buffer;

layout(binding = 0) coherent buffer Keys
{
  KeyType key[];
};

layout(binding = 1) coherent buffer Values
{
  ValueType value[];
};

layout(location = 0) uniform int count;

//VTK::BitonicFunctions::Dec

void main()
{
  for (uint h = 1; h <= WorkgroupSize; h *= 2)
  {
    memoryBarrierBuffer();
    barrier();
    compare_and_swap(flip(h));

    for (uint hh = h; hh >= 1; hh /= 2)
    {
      memoryBarrierBuffer();
      barrier();
      compare_and_swap(disperse(hh));
    }
  }
}
