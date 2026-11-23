// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUImageResliceMapper.h"

#include "Private/vtkWebGPUImageResliceMapperInternals.h"

#include "vtkImageSlice.h"
#include "vtkImageSliceMapper.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkWebGPUImageResliceMapper);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUImageResliceMapper::CreateOverrideAttributes()
{
  return vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkWebGPUImageResliceMapper()
  : Internals(new vtkInternals(this))
{
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::~vtkWebGPUImageResliceMapper() = default;

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "GPUResliceActive: " << (this->GPUResliceActive ? "On\n" : "Off\n");
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::ReleaseGraphicsResources(vtkWindow* window)
{
  this->Internals->ReleaseGraphicsResources(window);
  this->GPUResliceActive = false;
  this->Superclass::ReleaseGraphicsResources(window);
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::Render(vtkRenderer* renderer, vtkImageSlice* prop)
{
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (wgpuRenderer == nullptr)
  {
    this->GPUResliceActive = false;
    this->Superclass::Render(renderer, prop);
    return;
  }

  // A mapper may be shared by several props and renderers, and each of them takes one of the
  // two paths on its own.
  this->Internals->CountCall(wgpuRenderer, prop);
  switch (wgpuRenderer->GetRenderStage())
  {
    case vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources:
    {
      // The choice between the two paths is made here, and holds for the rest of the frame.
      std::string reason = this->Internals->GetFallbackReason(renderer, prop);
      bool active = reason.empty();
      if (active && !this->Internals->SyncDeviceResources(wgpuRenderer, prop))
      {
        active = false;
        reason = "a device resource could not be created";
      }
      if (this->Internals->SetActive(renderer, prop, active))
      {
        // The render bundle of the renderer holds the draw calls of the other path.
        wgpuRenderer->InvalidateBundle();
        if (!active)
        {
          this->Internals->ReleaseProp(renderer, prop);
        }
        else if (!this->Internals->AnyInactive())
        {
          this->SliceMapper->ReleaseGraphicsResources(renderer->GetRenderWindow());
        }
      }
      else if (!active)
      {
        // What a failed attempt left behind.
        this->Internals->ReleaseProp(renderer, prop);
      }
      // Say why once for each prop, unless the application asked for the CPU. Props that share
      // the mapper may take different paths, and each has a reason of its own.
      if (this->Internals->SetFallbackReason(renderer, prop, reason) && !active &&
        this->UseGPUReslice)
      {
        vtkWarningMacro(<< "Slicing the image on the CPU because " << reason << ".");
      }
      this->GPUResliceActive = active;
      break;
    }
    case vtkWebGPURenderer::RenderStageEnum::RecordingCommands:
      if (this->Internals->GetActive(renderer, prop))
      {
        this->Internals->RecordDrawCommands(wgpuRenderer, prop);
      }
      break;
    default:
      break;
  }

  if (this->Internals->GetActive(renderer, prop))
  {
    this->TimeToDraw = 0.0001;
  }
  else
  {
    // The superclass reslices on the CPU, and its slice mapper follows the stages by itself.
    this->Superclass::Render(renderer, prop);
  }
}

VTK_ABI_NAMESPACE_END
