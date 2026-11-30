// SPDX-FileCopyrightText: Copyright (c) F3D contributors
// SPDX-FileCopyrightText: Copyright (c) Tim Gfrerer
// SPDX-License-Identifier: BSD-3-Clause AND MIT
// Adapted from F3D and https://github.com/tgfrerer/island.
// See F3D_LICENSE.txt and vtkPointGaussianBitonicSortFunctions.glsl.
ivec2 disperse(uint h)
{
  uint t = gl_GlobalInvocationID.x;
  uint q = (t / h) * 2 * h;

  uint x = q + t % h;
  uint y = q + t % h + h;

  return ivec2(x, y);
}

ivec2 flip(uint h)
{
  uint t = gl_GlobalInvocationID.x;
  uint q = (t / h) * 2 * h;

  uint x = q + t % h;
  uint y = q + 2 * h - (t % h) - 1;

  return ivec2(x, y);
}

void swap_key(inout KeyType key1, inout KeyType key2)
{
  KeyType tmp = key1;
  key1 = key2;
  key2 = tmp;
}

void swap_value(inout ValueType value1, inout ValueType value2)
{
  ValueType tmp = value1;
  value1 = value2;
  value2 = tmp;
}

void compare_and_swap(ivec2 idx)
{
  if (idx.x < count && idx.y < count && key[idx.x] > key[idx.y])
  {
    swap_key(key[idx.x], key[idx.y]);
    swap_value(value[idx.x], value[idx.y]);
  }
}

/*
MIT License

Copyright (c) Tim Gfrerer

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
