#version 430

// SPDX-FileCopyrightText: Copyright (c) F3D contributors
// SPDX-License-Identifier: BSD-3-Clause
// Adapted from F3D's vtkF3DComputeDepthCS. See F3D_LICENSE.txt.

layout(local_size_x = 32) in;
layout(std430, binding = 0) readonly buffer Points { float point[]; };
layout(std430, binding = 1) readonly buffer Indices { uint index[]; };
layout(std430, binding = 2) writeonly buffer Depths { float depth[]; };
uniform vec3 viewDirection;
uniform int count;
uniform int paddedCount;

void main()
{
  for (uint i = gl_GlobalInvocationID.x; i < uint(paddedCount);
       i += gl_NumWorkGroups.x * 32u)
  {
    // Padding to a power of two is required by the bitonic sorting network.
    depth[i] = 3.402823466e+38;
    if (i < uint(count))
    {
      uint j = 3u * index[i];
      float d = dot(viewDirection, vec3(point[j], point[j + 1u], point[j + 2u]));
      // Padding entries have depth FLT_MAX and must sort after every splat, or
      // they take splats' places in the drawn range. Cap splat depths one step
      // below FLT_MAX.
      const float maxDepth = uintBitsToFloat(0x7f7ffffeu);
      // Only NaN and +/-inf have all exponent bits set. Test the bits directly,
      // since compilers may assume no NaNs and optimize isnan/isinf away.
      if ((floatBitsToUint(d) & 0x7f800000u) == 0x7f800000u)
      {
        // NaN compares false with everything; send it last, as the CPU sort does.
        d = d < 0.0 ? -maxDepth : maxDepth;
      }
      depth[i] = min(d, maxDepth);
    }
  }
}
