// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUFXAAFilter_h
#define vtkWebGPUFXAAFilter_h

#include "vtkRenderingWebGPUModule.h"

#include <memory>

VTK_ABI_NAMESPACE_BEGIN
class vtkFXAAOptions;
class vtkWebGPURenderWindow;

class VTKRENDERINGWEBGPU_EXPORT vtkWebGPUFXAAFilter
{
public:
  vtkWebGPUFXAAFilter();
  ~vtkWebGPUFXAAFilter();

  bool Execute(
    vtkWebGPURenderWindow* window, const int origin[2], const int size[2], vtkFXAAOptions* options);
  void ReleaseGraphicsResources();

private:
  struct Internals;
  std::unique_ptr<Internals> Internal;
};
VTK_ABI_NAMESPACE_END

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUFXAAFilter.h
