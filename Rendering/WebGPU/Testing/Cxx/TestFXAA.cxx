// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCoordinate.h"
#include "vtkDataObject.h"
#include "vtkFXAAOptions.h"
#include "vtkHardwareSelector.h"
#include "vtkInformation.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProp.h"
#include "vtkProperty.h"
#include "vtkProperty2D.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
struct Image
{
  int Width = 0;
  int Height = 0;
  std::vector<unsigned char> Color;
  std::vector<float> Depth;

  const unsigned char* Pixel(int x, int y) const
  {
    return this->Color.data() + 4 * (y * this->Width + x);
  }
};

bool Capture(vtkRenderWindow* window, Image& image)
{
  const int* size = window->GetActualSize();
  image.Width = size[0];
  image.Height = size[1];
  vtkNew<vtkUnsignedCharArray> pixels;
  if (!window->GetRGBACharPixelData(0, 0, size[0] - 1, size[1] - 1, 1, pixels) ||
    pixels->GetNumberOfValues() != static_cast<vtkIdType>(size[0]) * size[1] * 4)
  {
    std::cerr << "Could not capture FXAA color.\n";
    return false;
  }
  image.Color.assign(pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
  image.Depth.resize(static_cast<std::size_t>(size[0]) * size[1]);
  return window->GetZbufferData(0, 0, size[0] - 1, size[1] - 1, image.Depth.data()) != 0;
}

vtkSmartPointer<vtkActor> AddTriangle(vtkRenderer* renderer)
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(-0.8, -0.75, 0.0);
  points->InsertNextPoint(0.86, -0.48, 0.0);
  points->InsertNextPoint(-0.34, 0.79, 0.0);
  vtkNew<vtkCellArray> cells;
  cells->InsertNextCell({ 0, 1, 2 });
  vtkNew<vtkPolyData> data;
  data->SetPoints(points);
  data->SetPolys(cells);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(data);
  mapper->ScalarVisibilityOff();
  vtkSmartPointer<vtkActor> actor = vtkSmartPointer<vtkActor>::New();
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1.0, 1.0, 1.0);
  actor->GetProperty()->LightingOff();
  renderer->AddActor(actor);
  renderer->SetBackground(0.125, 0.125, 0.125);
  renderer->SetBackgroundAlpha(0.25);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetPosition(0.0, 0.0, 5.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetParallelScale(1.0);
  renderer->ResetCameraClippingRange();
  return actor;
}

vtkSmartPointer<vtkActor2D> MakeScreenPolygon(
  const std::vector<std::array<double, 2>>& vertices, const std::array<double, 3>& color)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> cells;
  cells->InsertNextCell(static_cast<vtkIdType>(vertices.size()));
  for (const auto& vertex : vertices)
  {
    cells->InsertCellPoint(points->InsertNextPoint(vertex[0], vertex[1], 0.0));
  }
  vtkNew<vtkPolyData> data;
  data->SetPoints(points);
  data->SetPolys(cells);
  vtkNew<vtkCoordinate> coordinates;
  coordinates->SetCoordinateSystemToDisplay();
  vtkNew<vtkPolyDataMapper2D> mapper;
  mapper->SetInputData(data);
  mapper->SetTransformCoordinate(coordinates);
  vtkSmartPointer<vtkActor2D> actor = vtkSmartPointer<vtkActor2D>::New();
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(color.data());
  return actor;
}

void AddOverlay(vtkRenderer* renderer)
{
  auto actor = MakeScreenPolygon(
    { { 6.0, 6.0 }, { 29.0, 6.0 }, { 29.0, 19.0 }, { 6.0, 19.0 } }, { 0.0, 1.0, 0.0 });
  renderer->AddViewProp(actor);
}

class VolumeProp : public vtkProp
{
public:
  static VolumeProp* New();
  vtkTypeMacro(VolumeProp, vtkProp);

  void SetActor(vtkActor2D* actor) { this->Actor = actor; }

  int RenderVolumetricGeometry(vtkViewport* viewport) override
  {
    return this->Actor->RenderOverlay(viewport);
  }

  void ReleaseGraphicsResources(vtkWindow* window) override
  {
    this->Actor->ReleaseGraphicsResources(window);
  }

private:
  vtkSmartPointer<vtkActor2D> Actor;
};
vtkStandardNewMacro(VolumeProp);

bool RenderPair(vtkRenderer* renderer, vtkRenderWindow* window, Image& plain, Image& aa)
{
  renderer->UseFXAAOff();
  window->Render();
  if (!Capture(window, plain))
  {
    return false;
  }
  renderer->UseFXAAOn();
  window->Render();
  if (!Capture(window, aa))
  {
    return false;
  }
  if (plain.Depth != aa.Depth)
  {
    std::cerr << "FXAA changed depth.\n";
    return false;
  }
  for (std::size_t i = 3; i < plain.Color.size(); i += 4)
  {
    if (plain.Color[i] != aa.Color[i])
    {
      std::cerr << "FXAA changed center alpha.\n";
      return false;
    }
  }
  return true;
}

bool CheckEdges(const Image& plain, const Image& aa, int firstX = 0)
{
  int changed = 0;
  int fractional = 0;
  int flatWhite = 0;
  for (int y = 0; y < aa.Height; ++y)
  {
    for (int x = firstX; x < aa.Width; ++x)
    {
      const auto* before = plain.Pixel(x, y);
      const auto* after = aa.Pixel(x, y);
      changed += std::abs(static_cast<int>(before[0]) - after[0]) > 2;
      fractional += after[0] > 34 && after[0] < 253;
      bool flat = x >= firstX + 3 && x + 3 < aa.Width && y >= 3 && y + 3 < aa.Height;
      for (int dy = -3; flat && dy <= 3; ++dy)
      {
        for (int dx = -3; flat && dx <= 3; ++dx)
        {
          flat = plain.Pixel(x + dx, y + dy)[0] == before[0];
        }
      }
      if (flat)
      {
        flatWhite += before[0] == 255;
        if (!std::equal(before, before + 4, after))
        {
          std::cerr << "FXAA changed a flat region at " << x << ',' << y << ".\n";
          return false;
        }
      }
    }
  }
  if (changed < 8 || fractional < 8 || flatWhite < 8)
  {
    std::cerr << "FXAA edge coverage was vacuous: " << changed << " changed, " << fractional
              << " intermediate pixels, " << flatWhite << " flat white pixels.\n";
    return false;
  }
  return true;
}

bool CheckSelection(vtkRenderer* renderer, vtkActor* actor, unsigned int x, unsigned int y)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
  selector->SetArea(x, y, x, y);
  vtkSmartPointer<vtkSelection> selection;
  selection.TakeReference(selector->Select());
  if (selection)
  {
    for (unsigned int i = 0; i < selection->GetNumberOfNodes(); ++i)
    {
      if (selection->GetNode(i)->GetProperties()->Get(vtkSelectionNode::PROP()) == actor)
      {
        return true;
      }
    }
  }
  std::cerr << "FXAA prevented hardware selection.\n";
  return false;
}

bool CheckViewportsAndOverlays()
{
  vtkNew<vtkRenderWindow> window;
  window->SetSize(258, 97);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> left;
  vtkNew<vtkRenderer> right;
  left->SetViewport(0.0, 0.0, 0.5, 1.0);
  right->SetViewport(0.5, 0.0, 1.0, 1.0);
  window->AddRenderer(left);
  window->AddRenderer(right);
  AddTriangle(left);
  AddTriangle(right);
  AddOverlay(right);
  Image plain, aa;
  if (!RenderPair(right, window, plain, aa) || !CheckEdges(plain, aa, 129))
  {
    return false;
  }
  for (int y = 0; y < aa.Height; ++y)
  {
    for (int x = 0; x < 129; ++x)
    {
      if (!std::equal(plain.Pixel(x, y), plain.Pixel(x, y) + 4, aa.Pixel(x, y)))
      {
        std::cerr << "FXAA modified a disabled renderer's viewport.\n";
        return false;
      }
    }
  }
  window->SetNumberOfLayers(2);
  vtkNew<vtkRenderer> overlay;
  overlay->SetLayer(1);
  window->AddRenderer(overlay);
  AddOverlay(overlay);
  if (!RenderPair(right, window, plain, aa))
  {
    return false;
  }
  int green = 0;
  for (int y = 0; y < aa.Height; ++y)
  {
    for (int x = 0; x < aa.Width; ++x)
    {
      const auto* before = plain.Pixel(x, y);
      if (before[0] == 0 && before[1] == 255 && before[2] == 0)
      {
        ++green;
        if (!std::equal(before, before + 4, aa.Pixel(x, y)))
        {
          std::cerr << "FXAA filtered a 2D overlay.\n";
          return false;
        }
      }
    }
  }
  if (green < 100)
  {
    std::cerr << "The overlay was not rendered.\n";
    return false;
  }
  return true;
}

bool CheckCustomPassBypass()
{
  vtkNew<vtkRenderWindow> window;
  window->SetSize(129, 97);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  window->AddRenderer(renderer);
  AddTriangle(renderer);
  vtkNew<vtkRenderStepsPass> pass;
  renderer->SetPass(pass);
  Image plain, aa;
  if (!RenderPair(renderer, window, plain, aa) || plain.Color != aa.Color)
  {
    std::cerr << "Automatic FXAA modified a custom render pass.\n";
    return false;
  }
  int white = 0;
  for (std::size_t i = 0; i < plain.Color.size(); i += 4)
  {
    white += plain.Color[i] == 255 && plain.Color[i + 1] == 255 && plain.Color[i + 2] == 255;
  }
  if (white < 200)
  {
    std::cerr << "The custom render pass did not render the scene.\n";
    return false;
  }
  return true;
}

bool CheckVolumeAndOverlayOrdering()
{
  vtkNew<vtkRenderWindow> window;
  window->SetSize(129, 97);
  window->SetMultiSamples(0);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  window->AddRenderer(renderer);
  AddTriangle(renderer);
  auto volumeActor =
    MakeScreenPolygon({ { 95.0, 75.0 }, { 125.0, 78.0 }, { 107.0, 93.0 } }, { 1.0, 0.0, 1.0 });
  vtkNew<VolumeProp> volume;
  volume->SetActor(volumeActor);
  renderer->AddViewProp(volume);
  auto overlay = MakeScreenPolygon(
    { { 103.0, 82.0 }, { 116.0, 82.0 }, { 116.0, 89.0 }, { 103.0, 89.0 } }, { 0.0, 1.0, 0.0 });
  renderer->AddViewProp(overlay);
  Image plain, aa;
  if (!RenderPair(renderer, window, plain, aa) || !CheckEdges(plain, aa))
  {
    return false;
  }
  int magenta = 0;
  for (int y = 73; y < 96; ++y)
  {
    for (int x = 93; x < 128; ++x)
    {
      const auto* before = plain.Pixel(x, y);
      magenta += before[0] == 255 && before[1] == 0 && before[2] == 255;
      if (!std::equal(before, before + 4, aa.Pixel(x, y)))
      {
        std::cerr << "FXAA filtered volume geometry or its edge neighborhood.\n";
        return false;
      }
    }
  }
  const auto* covered = aa.Pixel(109, 85);
  if (magenta < 50 || covered[0] != 0 || covered[1] != 255 || covered[2] != 0)
  {
    std::cerr << "Volumes and overlays did not retain their render order.\n";
    return false;
  }
  return true;
}

bool CheckComputePointCloud()
{
  vtkNew<vtkRenderWindow> window;
  window->SetSize(129, 97);
  window->SetMultiSamples(0);
  window->SetAlphaBitPlanes(1);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  window->AddRenderer(renderer);
  renderer->SetBackground(0.0, 0.0, 0.0);
  renderer->SetBackgroundAlpha(0.25);
  vtkNew<vtkPoints> points;
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(4);
  const unsigned char white[4] = { 255, 255, 255, 255 };
  for (int y = 0; y < 160; ++y)
  {
    const double py = -0.65 + 1.3 * y / 159.0;
    for (int x = 0; x < 160; ++x)
    {
      const double px = -0.65 + 1.3 * x / 159.0;
      if (px < 0.2 + 0.47 * py)
      {
        points->InsertNextPoint(px, py, 0.0);
        colors->InsertNextTypedTuple(white);
      }
    }
  }
  vtkNew<vtkPolyData> data;
  data->SetPoints(points);
  data->GetPointData()->SetScalars(colors);
  vtkNew<vtkWebGPUComputePointCloudMapper> mapper;
  mapper->SetInputData(data);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetPosition(0.0, 0.0, 5.0);
  camera->SetFocalPoint(0.0, 0.0, 0.0);
  camera->SetParallelScale(1.0);
  renderer->ResetCameraClippingRange();
  Image plain, aa;
  if (!RenderPair(renderer, window, plain, aa) || !CheckEdges(plain, aa))
  {
    std::cerr << "FXAA did not filter post-rasterization point-cloud output.\n";
    return false;
  }
  return true;
}
}

int TestFXAA(int, char*[])
{
  vtkNew<vtkRenderWindow> window;
  vtkNew<vtkRenderer> renderer;
  if (!vtkWebGPURenderWindow::SafeDownCast(window) || !vtkWebGPURenderer::SafeDownCast(renderer))
  {
    std::cerr << "This test requires the WebGPU rendering backend.\n";
    return EXIT_FAILURE;
  }
  window->SetSize(129, 97);
  window->SetMultiSamples(0);
  window->SetAlphaBitPlanes(1);
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->AddRenderer(renderer);
  auto actor = AddTriangle(renderer);
  if (renderer->GetUseFXAA())
  {
    std::cerr << "FXAA must be disabled by default.\n";
    return EXIT_FAILURE;
  }
  Image plain, aa, repeated;
  if (!RenderPair(renderer, window, plain, aa) || !CheckEdges(plain, aa))
  {
    return EXIT_FAILURE;
  }
  window->Render();
  if (!Capture(window, repeated) || repeated.Color != aa.Color || repeated.Depth != aa.Depth ||
    !CheckSelection(renderer, actor, 50, 45))
  {
    std::cerr << "FXAA was unstable across repeated frames or selection.\n";
    return EXIT_FAILURE;
  }
  vtkNew<vtkFXAAOptions> options;
  options->SetHardContrastThreshold(1.0f);
  renderer->SetFXAAOptions(options);
  window->Render();
  if (!Capture(window, repeated) || repeated.Color != plain.Color)
  {
    std::cerr << "The FXAA contrast threshold was ignored.\n";
    return EXIT_FAILURE;
  }
  renderer->SetFXAAOptions(nullptr);
  window->Render();
  if (!Capture(window, repeated) || repeated.Color != plain.Color)
  {
    std::cerr << "Clearing FXAAOptions discarded the last configuration.\n";
    return EXIT_FAILURE;
  }
  vtkNew<vtkFXAAOptions> defaults;
  renderer->SetFXAAOptions(defaults);
  window->SetSize(137, 103);
  if (!RenderPair(renderer, window, plain, aa) || !CheckEdges(plain, aa))
  {
    return EXIT_FAILURE;
  }
  defaults->SetEndpointSearchIterations(0);
  window->Render();
  if (!Capture(window, repeated))
  {
    return EXIT_FAILURE;
  }
  Image zeroIterations;
  window->Render();
  if (!Capture(window, zeroIterations) || zeroIterations.Color != repeated.Color)
  {
    std::cerr << "Zero-iteration FXAA was unstable.\n";
    return EXIT_FAILURE;
  }
  defaults->SetEndpointSearchIterations(12);
  window->Render();
  window->Finalize();
  window->Render();
  if (!Capture(window, repeated) || repeated.Color != aa.Color || repeated.Depth != aa.Depth)
  {
    std::cerr << "FXAA did not recover after finalization.\n";
    return EXIT_FAILURE;
  }
  renderer->RemoveActor(actor);
  for (const std::array<int, 2>& size : { std::array<int, 2>{ 1, 1 }, { 1, 7 }, { 7, 1 } })
  {
    window->SetSize(size[0], size[1]);
    if (!RenderPair(renderer, window, plain, aa) || plain.Color != aa.Color)
    {
      std::cerr << "FXAA changed a uniform tiny viewport.\n";
      return EXIT_FAILURE;
    }
  }
  return CheckViewportsAndOverlays() && CheckCustomPassBypass() &&
      CheckVolumeAndOverlayOrdering() && CheckComputePointCloud()
    ? EXIT_SUCCESS
    : EXIT_FAILURE;
}
