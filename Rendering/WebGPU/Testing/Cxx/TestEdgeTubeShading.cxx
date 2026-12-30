// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Edges drawn as tubes over a surface turn the normal around the edge. Checks that edges without a
// width or an opacity leave the shading of the surface alone, and that the normals stay valid where
// the distance to the nearest boundary edge is not known.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkIdTypeArray.h"
#include "vtkNew.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRecoverGeometryWireframe.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 200;

// A square of 8 x 8 cells, split into triangles. The owners divide it in 2 x 2 faces.
vtkSmartPointer<vtkPolyData> MakeSquare()
{
  constexpr int resolution = 8;
  vtkNew<vtkPoints> points;
  for (int j = 0; j <= resolution; ++j)
  {
    for (int i = 0; i <= resolution; ++i)
    {
      points->InsertNextPoint(2.0 * i / resolution - 1.0, 2.0 * j / resolution - 1.0, 0.0);
    }
  }
  vtkNew<vtkCellArray> polys;
  vtkNew<vtkIdTypeArray> owners;
  owners->SetName("Owners");
  for (int j = 0; j < resolution; ++j)
  {
    for (int i = 0; i < resolution; ++i)
    {
      const vtkIdType a = j * (resolution + 1) + i;
      const vtkIdType d = a + resolution + 1;
      polys->InsertNextCell({ a, a + 1, d + 1 });
      polys->InsertNextCell({ a, d + 1, d });
      const vtkIdType owner = (2 * i / resolution) + 2 * (2 * j / resolution);
      owners->InsertNextValue(owner);
      owners->InsertNextValue(owner);
    }
  }
  auto square = vtkSmartPointer<vtkPolyData>::New();
  square->SetPoints(points);
  square->SetPolys(polys);
  square->GetCellData()->AddArray(owners);
  return square;
}

// Draws the square, larger than the view, in white with white edges: only the shading of the edges
// shows.
struct Scene
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkPolyDataMapper> Mapper;
  vtkNew<vtkActor> Actor;

  Scene(vtkPolyData* square)
  {
    this->Window->SetMultiSamples(0);
    // The view starts at an odd pixel, so the 2 x 2 pixels that derivatives come from straddle the
    // screen tiles that boundary edges are sorted into.
    this->Window->SetSize(Size + 1, Size + 1);
    this->Renderer->SetViewport(1.0 / (Size + 1), 0.0, 1.0, static_cast<double>(Size) / (Size + 1));
    this->Window->AddRenderer(this->Renderer);
    this->Mapper->SetInputData(square);
    this->Mapper->ScalarVisibilityOff();
    this->Actor->SetMapper(this->Mapper);
    auto* property = this->Actor->GetProperty();
    property->SetColor(1.0, 1.0, 1.0);
    property->SetEdgeColor(1.0, 1.0, 1.0);
    property->SetAmbient(0.4);
    property->SetDiffuse(0.6);
    property->RenderLinesAsTubesOn();
    property->UseLineWidthForEdgeThicknessOff();
    this->Renderer->AddActor(this->Actor);
    auto* camera = this->Renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetParallelScale(0.9);
  }

  vtkSmartPointer<vtkUnsignedCharArray> Draw(bool edges, double width, double opacity)
  {
    auto* property = this->Actor->GetProperty();
    property->SetEdgeVisibility(edges);
    property->SetEdgeWidth(width);
    property->SetEdgeOpacity(opacity);
    this->Window->Render();
    auto pixels = vtkSmartPointer<vtkUnsignedCharArray>::New();
    this->Window->GetPixelData(1, 0, Size, Size - 1, 0, pixels);
    return pixels;
  }
};

// The pixels of `actual` that differ from those of `expected`.
vtkIdType CountDifferent(vtkUnsignedCharArray* expected, vtkUnsignedCharArray* actual)
{
  if (expected->GetNumberOfValues() != actual->GetNumberOfValues())
  {
    return -1;
  }
  vtkIdType different = 0;
  for (vtkIdType i = 0; i < expected->GetNumberOfTuples(); ++i)
  {
    different +=
      std::abs(expected->GetTypedComponent(i, 0) - actual->GetTypedComponent(i, 0)) > 4 ? 1 : 0;
  }
  return different;
}

// The pixels that differ from those of the image turned upside down, near the horizontal edge and
// away from the vertical ones, where the nearest edge changes.
vtkIdType CountAsymmetric(vtkUnsignedCharArray* pixels)
{
  vtkIdType asymmetric = 0;
  for (int j = 0; j < Size / 2; ++j)
  {
    for (int i = 20; i < 80; ++i)
    {
      const int lower = pixels->GetTypedComponent(j * Size + i, 0);
      const int upper = pixels->GetTypedComponent((Size - 1 - j) * Size + i, 0);
      asymmetric += std::abs(lower - upper) > 20 ? 1 : 0;
    }
  }
  return asymmetric;
}

// The pixels that are darker than the ambient light makes them, whatever the normal.
vtkIdType CountUnlit(vtkUnsignedCharArray* pixels)
{
  vtkIdType unlit = 0;
  for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
  {
    unlit += pixels->GetTypedComponent(i, 0) < 80 ? 1 : 0;
  }
  return unlit;
}

bool Check(const std::string& what, vtkIdType wrongPixels)
{
  std::cout << what << ": " << wrongPixels << " wrong pixels.\n";
  if (wrongPixels != 0)
  {
    std::cerr << "FAILED: " << what << "\n";
  }
  return wrongPixels == 0;
}

bool TestShading(const std::string& shaders)
{
  bool success = true;
  Scene scene(MakeSquare());
  auto surface = scene.Draw(false, 8.0, 1.0);
  success &= Check(shaders + ": a surface without edges is lit", CountUnlit(surface));
  auto tubes = scene.Draw(true, 8.0, 1.0);
  const vtkIdType shaded = CountDifferent(surface, tubes);
  std::cout << shaders << ": edge tubes change " << shaded << " pixels.\n";
  if (shaded < Size * Size / 20)
  {
    std::cerr << "FAILED: " << shaders << ": edge tubes are shaded\n";
    success = false;
  }
  success &= Check(shaders + ": the shading of edge tubes is valid", CountUnlit(tubes));
  success &= Check(shaders + ": edges of width 0 do not change the shading",
    CountDifferent(surface, scene.Draw(true, 0.0, 1.0)));
  success &= Check(shaders + ": edges of opacity 0 do not change the shading",
    CountDifferent(surface, scene.Draw(true, 8.0, 0.0)));
  return success;
}

// The edges of the original faces, which the fragments of several triangles look up. The Slang
// shaders draw the edges of the triangles instead.
bool TestBoundaryEdges()
{
  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputData(MakeSquare());
  recover->SetCellIdsAttribute("Owners");
  recover->PreserveOriginalPointIdsOn();
  recover->Update();
  Scene scene(recover->GetOutput());
  scene.Draw(true, 1.0, 1.0);
  auto* window = vtkWebGPURenderWindow::SafeDownCast(scene.Window);
  WGPULimits limits = WGPU_LIMITS_INIT;
  if (!window ||
    wgpuDeviceGetLimits(window->GetWGPUConfiguration()->GetDevice(), &limits) != WGPUStatus_Success)
  {
    std::cerr << "FAILED: this test needs a WebGPU device\n";
    return false;
  }
  // As in TestSurfaceBoundaryEdges: with fewer buffers, the mapper falls back to triangle edges.
  if (limits.maxStorageBuffersPerShaderStage < 9)
  {
    std::cout << "The device has too few storage buffers for boundary edges.\n";
    return true;
  }
  // The width decides how far an edge reaches into the next tile.
  vtkIdType asymmetric = 0;
  for (double width = 1.0; width <= 16.0; width += 0.5)
  {
    asymmetric += CountAsymmetric(scene.Draw(true, width, 1.0));
  }
  return Check("WGSL: the shading of boundary edge tubes is valid", asymmetric);
}
}

int TestEdgeTubeShading(int, char*[])
{
  const bool useSlang = vtkWebGPUShaderProperty::GetGlobalUseSlang();
  vtkWebGPUShaderProperty::GlobalUseSlangOff();
  bool success = TestShading("WGSL");
  success &= TestBoundaryEdges();
  if (vtkSlangShaderManager::IsSlangAvailable())
  {
    vtkWebGPUShaderProperty::GlobalUseSlangOn();
    success &= TestShading("Slang");
  }
  vtkWebGPUShaderProperty::SetGlobalUseSlang(useSlang);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
