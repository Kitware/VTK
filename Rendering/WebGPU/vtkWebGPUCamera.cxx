// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUCamera.h"

#include "vtkMatrix3x3.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkWebGPURenderer.h"
#include "vtk_wgpu.h" // for WebGPU C API

#include <cstdint> // for uint32_t

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUCamera);

//------------------------------------------------------------------------------
vtkWebGPUCamera::vtkWebGPUCamera() = default;

//------------------------------------------------------------------------------
vtkWebGPUCamera::~vtkWebGPUCamera() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUCamera::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::Render(vtkRenderer* renderer)
{
  this->UpdateStereo(renderer);
  this->CacheSceneTransforms(renderer);
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::CacheSceneTransforms(vtkRenderer* renderer)
{
  if (renderer == nullptr && this->LastRenderer == nullptr)
  {
    return;
  }
  // has the camera changed?
  if (renderer != this->LastRenderer || this->MTime > this->KeyMatrixTime ||
    renderer->GetMTime() > this->KeyMatrixTime)
  {
    auto [originX, originY, width, height] = this->ComputeYInvertedViewport(renderer);
    this->CacheSceneTransforms(renderer->GetTiledAspectRatio(), originX, originY, width, height);
    this->LastRenderer = renderer;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::CacheSceneTransforms(int width, int height)
{
  const double aspect = height > 0 ? static_cast<double>(width) / height : 1.0;
  this->CacheSceneTransforms(aspect, 0, 0, width, height);
  // The viewport of a renderer is no longer the one that is cached.
  this->LastRenderer = nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::CacheSceneTransforms(
  double aspect, int originX, int originY, int width, int height)
{
  vtkMatrix4x4* view = this->GetModelViewTransformMatrix();
  SceneTransforms& st = this->CachedSceneTransforms;

  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      st.ViewMatrix[i][j] = view->GetElement(j, i);
    }
  }
  // since directx, vulkan and metal expect z-coordinate to lie in [0, 1] instead of [-1, 1],
  // webgpu culls fragments that have a z outside of [0, 1]; even for opengl backend.
  vtkMatrix4x4* projection = this->GetProjectionTransformMatrix(aspect, /*nearz=*/0, /*farz=*/1);
  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      // transpose because, shader will interpret it in a column-major order.
      st.ProjectionMatrix[i][j] = projection->GetElement(j, i);
    }
  }
  // normal matrix
  for (int i = 0; i < 3; ++i)
  {
    for (int j = 0; j < 3; ++j)
    {
      // need to transpose.
      // but do not transpose, shader will interpret it in a column-major order.
      this->NormalMatrix->SetElement(i, j, view->GetElement(i, j));
    }
  }
  this->NormalMatrix->Invert();
  for (int i = 0; i < 3; ++i)
  {
    for (int j = 0; j < 3; ++j)
    {
      // transpose because, shader will interpret it in a column-major order.
      st.NormalMatrix[i][j] = this->NormalMatrix->GetElement(i, j);
    }
  }
  projection->Invert();
  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      // transpose because, shader will interpret it in a column-major order.
      st.InvertedProjectionMatrix[i][j] = projection->GetElement(j, i);
    }
  }
  st.Viewport[0] = originX;
  st.Viewport[1] = originY;
  st.Viewport[2] = width;
  st.Viewport[3] = height;
  st.Flags = this->ParallelProjection ? 1u : 0u;

  this->KeyMatrixTime.Modified();
}

//------------------------------------------------------------------------------
std::tuple<int, int, int, int> vtkWebGPUCamera::ComputeYInvertedViewport(vtkRenderer* renderer)
{
  int origin[2];
  int width, height;
  renderer->GetTiledSizeAndOrigin(&width, &height, &origin[0], &origin[1]);
  if (auto* window = renderer->GetVTKWindow())
  {
    // origin, width and height are in the composited window coordinate system, so use actual size
    // instead of the individual tile size.
    int* actSize = window->GetActualSize();
    origin[1] = actSize[1] - origin[1] - height;
  }
  return { origin[0], origin[1], width, height };
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::UpdateViewport(vtkRenderer* renderer)
{
  auto rpassEncoder = reinterpret_cast<vtkWebGPURenderer*>(renderer)->GetRenderPassEncoder();
  auto [originX, originY, width, height] = this->ComputeYInvertedViewport(renderer);
  // Set viewport frustum
  wgpuRenderPassEncoderSetViewport(rpassEncoder, originX, originY, static_cast<float>(width),
    static_cast<float>(height), 0.0, 1.0);
  if (this->UseScissor)
  {
    // Set scissor rectangle
    wgpuRenderPassEncoderSetScissorRect(rpassEncoder,
      static_cast<uint32_t>(this->ScissorRect.GetLeft()),
      static_cast<uint32_t>(this->ScissorRect.GetBottom()),
      static_cast<uint32_t>(this->ScissorRect.GetWidth()),
      static_cast<uint32_t>(this->ScissorRect.GetHeight()));
    this->UseScissor = false;
  }
  else if (width > 0 && height > 0)
  {
    // zero width/height case causes validation error. it can happen for certail tiled
    // configurations.
    wgpuRenderPassEncoderSetScissorRect(
      rpassEncoder, originX, originY, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUCamera::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

VTK_ABI_NAMESPACE_END
