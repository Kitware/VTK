// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file   vtkWebGPUVolumeOpacityExtremes.h
 * @brief  Extremes of a tabulated opacity function between any two of its entries.
 *
 * Whether a block of a volume shows anything is a question about the opacity function over the
 * range of scalars the block holds. The table built here answers it with two reads, on the device
 * for every acceleration cell and on the host for the bricks of the pool, so the two must agree
 * on its layout: level \c l holds, at entry \c i, the minimum and the maximum of the
 * <tt>1 << l</tt> entries of the function starting at \c i.
 */

#ifndef vtkWebGPUVolumeOpacityExtremes_h
#define vtkWebGPUVolumeOpacityExtremes_h

#include "Private/vtkWebGPUVolumeRayCastContribution.h"

#include <algorithm>
#include <cstddef>

VTK_ABI_NAMESPACE_BEGIN

namespace vtkWebGPUVolumeOpacityExtremes
{
constexpr int TableSize = vtkWebGPUVolumeTransferFunctionSize;

/// The level that covers at least half of a run of \a length entries, which is the one two
/// overlapping reads answer the run from.
constexpr int LevelOf(int length)
{
  int level = 0;
  while ((2 << level) <= length)
  {
    ++level;
  }
  return level;
}

constexpr int Levels = LevelOf(TableSize) + 1;
/// Floats one function takes: a minimum and a maximum per entry of every level.
constexpr std::size_t Size = static_cast<std::size_t>(Levels) * TableSize * 2;

/// Fill \a extremes, Size floats, from the TableSize entries of \a values.
inline void Build(const float* values, float* extremes)
{
  for (int i = 0; i < TableSize; ++i)
  {
    extremes[2 * i] = values[i];
    extremes[2 * i + 1] = values[i];
  }
  for (int level = 1; level < Levels; ++level)
  {
    const int span = 1 << level;
    const int half = span >> 1;
    const float* below = extremes + static_cast<std::size_t>(level - 1) * TableSize * 2;
    float* here = extremes + static_cast<std::size_t>(level) * TableSize * 2;
    for (int i = 0; i + span <= TableSize; ++i)
    {
      here[2 * i] = std::min(below[2 * i], below[2 * (i + half)]);
      here[2 * i + 1] = std::max(below[2 * i + 1], below[2 * (i + half) + 1]);
    }
    // No run of this length starts here. Left defined all the same, since it goes to the device.
    for (int i = std::max(TableSize - span + 1, 0); i < TableSize; ++i)
    {
      here[2 * i] = below[2 * i];
      here[2 * i + 1] = below[2 * i + 1];
    }
  }
}

/// The extremes of the function over the entries \a first to \a last, both included.
inline void Query(const float* extremes, int first, int last, float& low, float& high)
{
  first = std::clamp(first, 0, TableSize - 1);
  last = std::clamp(last, first, TableSize - 1);
  const int level = LevelOf(last - first + 1);
  const float* here = extremes + static_cast<std::size_t>(level) * TableSize * 2;
  const int second = last - (1 << level) + 1;
  low = std::min(here[2 * first], here[2 * second]);
  high = std::max(here[2 * first + 1], here[2 * second + 1]);
}
}

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUVolumeOpacityExtremes.h
