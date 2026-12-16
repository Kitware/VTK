// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// vtkWebGPUSurfaceLIC convolves what Slang hooks wrote into the ids target: a plane whose
// hook writes a constant screen direction and a noise fixed to the surface comes out
// streaked along that direction (neighbouring pixels alike along it, unlike across it),
// the background is left alone, and so is another renderer's viewport. A picture rendered
// in tiles (vtkWindowToImageFilter's scale) is convolved too.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUSurfaceLIC.h"
#include "vtkWindowToImageFilter.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 128;

// The field's screen direction is x (or y when `vertical` is 1), magnitude 1; the noise
// is a hash of the model-space lattice cell, about a pixel wide.
const char* Module = R"(
module lic_field;
import slangkit_hooks;

uint hash(uint x)
{
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

public struct LICField : IShaderHooks {
  float vertical;
  public override void output(inout FragmentContext f) {
    f.color = float4(0.8f, 0.8f, 0.8f, 1.f);
    float2 dir = vertical > 0.5f ? float2(0.f, 1.f) : float2(1.f, 0.f);
    float w = mul(f.modelToClip, float4(f.positionMC, 1.f)).w;
    int2 cell = int2(floor(f.positionMC.xy * 128.f)) + int2(1024, 1024);
    float noise = float(hash(uint(cell.x) * 4099u + uint(cell.y)) & 0xffffu) / 65535.f;
    f.ids = uint4(f32tof16(dir.x) | (f32tof16(dir.y) << 16), asuint(1.f), asuint(w),
      asuint(noise));
  }
};
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

struct Differences
{
  double AlongX = 0.0;
  double AlongY = 0.0;
};

// The mean difference of the red channel between neighbours along x and along y, inside
// the plane (well away from its edges), in a picture `width` pixels wide whose viewport
// starts at x = `offset`.
Differences Measure(vtkUnsignedCharArray* pixels, int width = Size, int offset = 0)
{
  Differences d;
  int count = 0;
  for (int y = 40; y < 88; ++y)
  {
    for (int x = offset + 40; x < offset + 88; ++x)
    {
      const int here = pixels->GetValue(3 * (y * width + x));
      d.AlongX += std::abs(pixels->GetValue(3 * (y * width + x + 1)) - here);
      d.AlongY += std::abs(pixels->GetValue(3 * ((y + 1) * width + x)) - here);
      ++count;
    }
  }
  d.AlongX /= count;
  d.AlongY /= count;
  return d;
}
}

int TestWebGPUSurfaceLIC(int, char*[])
{
  vtkNew<vtkRenderWindow> window;
  if (vtkWebGPURenderWindow::SafeDownCast(window) == nullptr)
  {
    return Fail("this test needs the WebGPU rendering backend");
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }
  window->SetSize(Size, Size);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);

  // A plane 0.8 wide facing the camera, 128 pixels a unit.
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-0.4, -0.4, 0.0);
  plane->SetPoint1(0.4, -0.4, 0.0);
  plane->SetPoint2(-0.4, 0.4, 0.0);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->SetSlangModule(Module);
  property->SetSlangSpecialization("IShaderHooks", "LICField");
  property->GetFragmentCustomUniforms()->SetUniformf("hooks.vertical", 0.f);

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.0, 0.0, 1.0);
  renderer->AddActor(actor);
  window->AddRenderer(renderer);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetFocalPoint(0, 0, 0);
  camera->SetPosition(0, 0, 1);
  camera->SetViewUp(0, 1, 0);
  camera->SetParallelScale(0.5);
  renderer->ResetCameraClippingRange();

  vtkNew<vtkUnsignedCharArray> pixels;
  window->Render();
  window->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const Differences plain = Measure(pixels);
  if (plain.AlongX > 0.5 || plain.AlongY > 0.5)
  {
    return Fail("without a LIC the plane is not its plain colour");
  }

  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  vtkNew<vtkWebGPUSurfaceLIC> lic;
  wgpuRenderer->SetSurfaceLIC(lic);
  window->Render();
  window->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const Differences horizontal = Measure(pixels);
  std::cout << "field along x: mean neighbour difference along x " << horizontal.AlongX
            << ", along y " << horizontal.AlongY << "\n";
  if (!(horizontal.AlongY > 4.0 && horizontal.AlongX < 0.5 * horizontal.AlongY))
  {
    return Fail("the LIC is not streaked along x");
  }
  // The background (blue) is not convolved.
  if (pixels->GetValue(0) != 0 || pixels->GetValue(1) != 0 || pixels->GetValue(2) != 255)
  {
    return Fail("the LIC changed the background");
  }

  property->GetFragmentCustomUniforms()->SetUniformf("hooks.vertical", 1.f);
  window->Render();
  window->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const Differences vertical = Measure(pixels);
  std::cout << "field along y: mean neighbour difference along x " << vertical.AlongX
            << ", along y " << vertical.AlongY << "\n";
  if (!(vertical.AlongX > 4.0 && vertical.AlongY < 0.5 * vertical.AlongX))
  {
    return Fail("the LIC is not streaked along y");
  }

  // In tiles: each tile is the window's size, the picture twice as wide and high.
  vtkNew<vtkWindowToImageFilter> tiles;
  tiles->SetInput(window);
  tiles->SetScale(2);
  tiles->SetInputBufferTypeToRGB();
  tiles->ReadFrontBufferOff();
  tiles->Update();
  auto* picture =
    vtkUnsignedCharArray::SafeDownCast(tiles->GetOutput()->GetPointData()->GetScalars());
  if (!picture || picture->GetNumberOfTuples() != 4 * Size * Size)
  {
    return Fail("vtkWindowToImageFilter made no picture twice the window's size");
  }
  // The measured square is in the first tile, inside the plane (twice as big).
  const Differences tiled = Measure(picture, 2 * Size, 0);
  std::cout << "in tiles: mean neighbour difference along x " << tiled.AlongX << ", along y "
            << tiled.AlongY << "\n";
  if (!(tiled.AlongX > 4.0 && tiled.AlongY < 0.5 * tiled.AlongX))
  {
    return Fail("the LIC does not run on a picture rendered in tiles");
  }

  // Without the LIC, the plain colour again.
  wgpuRenderer->SetSurfaceLIC(nullptr);
  window->Render();
  window->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const Differences removed = Measure(pixels);
  if (removed.AlongX > 0.5 || removed.AlongY > 0.5)
  {
    return Fail("a removed LIC still runs");
  }

  // Two renderers side by side, the LIC on the left one only: the right one's plane, whose
  // hooks write the same field, is left alone, since the passes run over the viewport of
  // the renderer that has them.
  property->GetFragmentCustomUniforms()->SetUniformf("hooks.vertical", 0.f);
  window->SetSize(2 * Size, Size);
  renderer->SetViewport(0.0, 0.0, 0.5, 1.0);
  wgpuRenderer->SetSurfaceLIC(lic);
  vtkNew<vtkActor> other;
  other->SetMapper(mapper);
  other->SetShaderProperty(actor->GetShaderProperty());
  vtkNew<vtkRenderer> right;
  right->SetViewport(0.5, 0.0, 1.0, 1.0);
  right->SetBackground(0.0, 0.0, 1.0);
  right->AddActor(other);
  right->SetActiveCamera(camera);
  window->AddRenderer(right);
  window->Render();
  window->GetPixelData(0, 0, 2 * Size - 1, Size - 1, 1, pixels);
  const Differences left = Measure(pixels, 2 * Size, 0);
  const Differences beside = Measure(pixels, 2 * Size, Size);
  std::cout << "two viewports: the left's neighbour differences along x " << left.AlongX
            << ", along y " << left.AlongY << "; the right's " << beside.AlongX << ", "
            << beside.AlongY << "\n";
  if (!(left.AlongY > 4.0 && left.AlongX < 0.5 * left.AlongY))
  {
    return Fail("the LIC is not streaked in its renderer's viewport");
  }
  if (beside.AlongX > 0.5 || beside.AlongY > 0.5)
  {
    return Fail("the LIC ran over another renderer's viewport");
  }
  return EXIT_SUCCESS;
}
