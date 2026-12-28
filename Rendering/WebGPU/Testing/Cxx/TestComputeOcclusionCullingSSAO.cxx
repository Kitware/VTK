// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks that a layer with SSAO and the occlusion culler composites its translucent geometry over
// the layer below once, and that the overlays of culled frames are drawn with UseSSAO or FXAA. The
// culler makes the renderer record the frame once to fill the depth buffer, and the renderer then
// records it again into the same texture, which the SSAO stage blends over the render window. A
// flat plane facing the camera is not occluded, so the image must match the one rendered without
// SSAO.

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCoordinate.h"
#include "vtkCullerCollection.h"
#include "vtkFrustumCoverageCuller.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkPropAssembly.h"
#include "vtkProperty.h"
#include "vtkProperty2D.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAOPass.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputeOcclusionCuller.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
constexpr int Size = 128;

void Center(vtkRenderWindow* window, int rgb[3])
{
  // The culler only records the frame first when props were visible in the previous one.
  for (int i = 0; i < 3; ++i)
  {
    window->Render();
  }
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, Size - 1, Size - 1, 0, pixels);
  const unsigned char* p = pixels->GetPointer(4 * (Size / 2 * Size + Size / 2));
  std::copy(p, p + 3, rgb);
}

// A plane, at the given depth and rotated about the view direction, with an opaque square overlay
// from (corner, corner) to (corner + 30, corner + 30) in display coordinates: one prop with
// geometry for the cullers and an overlay.
vtkSmartPointer<vtkPropAssembly> MakeAssembly(
  double z, double rotation, double corner, const std::array<unsigned char, 3>& color)
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetCenter(0.0, 0.0, z);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->RotateZ(rotation);

  vtkNew<vtkPoints> points;
  points->InsertNextPoint(corner, corner, 0.0);
  points->InsertNextPoint(corner + 30.0, corner, 0.0);
  points->InsertNextPoint(corner + 30.0, corner + 30.0, 0.0);
  points->InsertNextPoint(corner, corner + 30.0, 0.0);
  vtkNew<vtkCellArray> cells;
  const vtkIdType ids[4] = { 0, 1, 2, 3 };
  cells->InsertNextCell(4, ids);
  vtkNew<vtkPolyData> square;
  square->SetPoints(points);
  square->SetPolys(cells);
  vtkNew<vtkCoordinate> display;
  display->SetCoordinateSystemToDisplay();
  vtkNew<vtkPolyDataMapper2D> squareMapper;
  squareMapper->SetInputData(square);
  squareMapper->SetTransformCoordinate(display);
  vtkNew<vtkActor2D> overlay;
  overlay->SetMapper(squareMapper);
  overlay->GetProperty()->SetColor(color[0] / 255.0, color[1] / 255.0, color[2] / 255.0);

  auto assembly = vtkSmartPointer<vtkPropAssembly>::New();
  assembly->AddPart(actor);
  assembly->AddPart(overlay);
  return assembly;
}

std::vector<unsigned char> Grab(vtkRenderWindow* window)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, Size - 1, Size - 1, 0, pixels);
  return std::vector<unsigned char>(
    pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
}
}

int TestComputeOcclusionCullingSSAO(int, char*[])
{
  bool ok = true;
  for (const bool deepFramebuffer : { false, true })
  {
    vtkNew<vtkRenderWindow> window;
    window->SetMultiSamples(0);
    window->SetSize(Size, Size);
    window->SetNumberOfLayers(2);
    // The occlusion culler uses the resources of the render window.
    window->Initialize();

    vtkNew<vtkRenderer> below;
    below->SetBackground(0.0, 0.0, 1.0);
    window->AddRenderer(below);

    vtkNew<vtkPlaneSource> plane;
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputConnection(plane->GetOutputPort());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    actor->GetProperty()->SetColor(1.0, 0.0, 0.0);
    actor->GetProperty()->SetOpacity(0.5);
    actor->GetProperty()->LightingOff();

    vtkNew<vtkRenderer> over;
    over->SetLayer(1);
    over->AddActor(actor);
    over->ResetCamera();
    over->GetCullers()->RemoveAllItems();
    vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
    culler->SetRenderWindow(vtkWebGPURenderWindow::SafeDownCast(window));
    over->GetCullers()->AddItem(culler);
    auto* wgpuOver = vtkWebGPURenderer::SafeDownCast(over);
    // Render bundles would replay every prop and leave nothing for the culler to do.
    wgpuOver->UseRenderBundlesOff();
    wgpuOver->SetUseDeepFramebufferTransparency(deepFramebuffer);
    window->AddRenderer(over);

    int reference[3];
    Center(window, reference);
    // Half red over blue, composited once whichever recording drew the plane.
    if (std::abs(reference[0] - 128) > 2 || reference[1] > 2 || std::abs(reference[2] - 128) > 2)
    {
      std::cerr << "The culler composites the layer as " << reference[0] << ", " << reference[1]
                << ", " << reference[2] << (deepFramebuffer ? " with the deep framebuffer" : "")
                << " rather than 128, 0, 128\n";
      ok = false;
    }

    const std::string transparency =
      deepFramebuffer ? " with the deep framebuffer" : " with ordinary transparency";
    over->UseSSAOOn();
    int withSSAO[3];
    Center(window, withSSAO);
    over->UseSSAOOff();

    vtkNew<vtkRenderStepsPass> steps;
    vtkNew<vtkSSAOPass> ssao;
    ssao->SetIntensityScale(0.0);
    static_cast<vtkImageProcessingPass*>(ssao)->SetDelegatePass(steps);
    over->SetPass(ssao);
    int withPass[3];
    Center(window, withPass);
    over->SetPass(nullptr);
    ssao->ReleaseGraphicsResources(window);

    for (const auto& [label, rgb] :
      { std::make_pair("UseSSAO", withSSAO), std::make_pair("vtkSSAOPass", withPass) })
    {
      int difference = 0;
      for (int c = 0; c < 3; ++c)
      {
        difference = std::max(difference, std::abs(rgb[c] - reference[c]));
      }
      if (difference > 2)
      {
        std::cerr << label << transparency << " composites the layer as " << rgb[0] << ", "
                  << rgb[1] << ", " << rgb[2] << " rather than " << reference[0] << ", "
                  << reference[1] << ", " << reference[2] << "\n";
        ok = false;
      }
    }
  }
  // The culler records the props that were visible in the previous frame first and leaves them out
  // of the recording of the rest of the frame. With UseSSAO or FXAA, the renderer draws their
  // overlays after the frame, so it must keep those of both recordings, and FXAA must still apply
  // when the culler's recording drew every prop.
  for (const bool fxaa : { false, true })
  {
    vtkNew<vtkRenderWindow> window;
    window->SetMultiSamples(0);
    window->SetSize(Size, Size);
    window->Initialize();

    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(0.2, 0.3, 0.4);
    // Tilted, so that its edges are aliased.
    renderer->AddViewProp(MakeAssembly(0.0, 30.0, 10, { 0, 255, 0 }));
    renderer->ResetCamera();
    renderer->GetActiveCamera()->Zoom(0.8);
    renderer->GetCullers()->RemoveAllItems();
    vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
    culler->SetRenderWindow(vtkWebGPURenderWindow::SafeDownCast(window));
    renderer->GetCullers()->AddItem(culler);
    vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();
    renderer->SetUseSSAO(!fxaa);
    renderer->SetUseFXAA(fxaa);
    window->AddRenderer(renderer);

    std::vector<unsigned char> image;
    for (int frame = 0; frame < 3; ++frame)
    {
      image = Grab(window);
      const unsigned char* p = &image[4 * (25 * Size + 25)];
      if (p[0] > 2 || p[1] < 253 || p[2] > 2)
      {
        std::cerr << (fxaa ? "FXAA" : "UseSSAO") << " with the culler draws the overlay as "
                  << int(p[0]) << ", " << int(p[1]) << ", " << int(p[2]) << " in frame " << frame
                  << " rather than green\n";
        ok = false;
      }
    }
    if (fxaa)
    {
      renderer->UseFXAAOff();
      std::vector<unsigned char> aliased;
      for (int frame = 0; frame < 3; ++frame)
      {
        aliased = Grab(window);
      }
      int smoothed = 0;
      for (std::size_t i = 0; i < image.size(); i += 4)
      {
        for (int c = 0; c < 3; ++c)
        {
          if (std::abs(int(image[i + c]) - int(aliased[i + c])) > 8)
          {
            ++smoothed;
            break;
          }
        }
      }
      if (smoothed < 10)
      {
        std::cerr << "FXAA with the culler smooths " << smoothed << " pixels of the edges\n";
        ok = false;
      }
    }
  }

  // The renderer draws deferred overlays in the order a culler gave the props: back to front here,
  // so the overlay of the nearer plane, added first, is drawn over that of the farther one.
  {
    vtkNew<vtkRenderWindow> window;
    window->SetMultiSamples(0);
    window->SetSize(Size, Size);
    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(0.2, 0.3, 0.4);
    renderer->AddViewProp(MakeAssembly(0.5, 0.0, 10, { 255, 0, 0 }));
    renderer->AddViewProp(MakeAssembly(-0.5, 0.0, 20, { 0, 255, 0 }));
    renderer->ResetCamera();
    renderer->GetCullers()->RemoveAllItems();
    vtkNew<vtkFrustumCoverageCuller> culler;
    culler->SetSortingStyleToBackToFront();
    renderer->GetCullers()->AddItem(culler);
    vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();
    window->AddRenderer(renderer);
    const std::vector<unsigned char> reference = Grab(window);
    const unsigned char* expected = &reference[4 * (25 * Size + 25)];
    for (const bool fxaa : { false, true })
    {
      renderer->SetUseSSAO(!fxaa);
      renderer->SetUseFXAA(fxaa);
      const std::vector<unsigned char> image = Grab(window);
      const unsigned char* p = &image[4 * (25 * Size + 25)];
      if (std::abs(p[0] - expected[0]) > 2 || std::abs(p[1] - expected[1]) > 2 ||
        std::abs(p[2] - expected[2]) > 2)
      {
        std::cerr << (fxaa ? "FXAA" : "UseSSAO") << " draws overlapping overlays as " << int(p[0])
                  << ", " << int(p[1]) << ", " << int(p[2]) << " rather than " << int(expected[0])
                  << ", " << int(expected[1]) << ", " << int(expected[2]) << "\n";
        ok = false;
      }
    }
  }
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
