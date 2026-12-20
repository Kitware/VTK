// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkBrush.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkContext2D.h"
#include "vtkContextActor.h"
#include "vtkContextItem.h"
#include "vtkContextScene.h"
#include "vtkCullerCollection.h"
#include "vtkElevationFilter.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPen.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkSkybox.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkStringOutputWindow.h"
#include "vtkTesting.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUComputeFrustumCuller.h"
#include "vtkWebGPUComputeOcclusionCuller.h"
#include "vtkWebGPUComputePointCloudMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace
{
constexpr int Size = 120;

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

void Grab(vtkRenderWindow* renWin, int frames, vtkUnsignedCharArray* pixels,
  std::vector<float>& depth, int& props)
{
  for (int frame = 0; frame < frames; ++frame)
  {
    renWin->Render();
  }
  props = renWin->GetRenderers()->GetFirstRenderer()->GetNumberOfPropsRendered();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  depth.assign(Size * Size, 0.f);
  renWin->GetZbufferData(0, 0, Size - 1, Size - 1, depth.data());
}

double DifferingFraction(vtkUnsignedCharArray* a, vtkUnsignedCharArray* b, int threshold)
{
  const vtkIdType n = a->GetNumberOfTuples();
  const int comps = a->GetNumberOfComponents();
  vtkIdType differing = 0;
  for (vtkIdType i = 0; i < n; ++i)
  {
    int maxDiff = 0;
    for (int c = 0; c < 3; ++c)
    {
      const int d = std::abs(static_cast<int>(a->GetValue(i * comps + c)) -
        static_cast<int>(b->GetValue(i * comps + c)));
      maxDiff = d > maxDiff ? d : maxDiff;
    }
    differing += maxDiff > threshold ? 1 : 0;
  }
  return static_cast<double>(differing) / static_cast<double>(n);
}

void AddSphere(vtkRenderer* renderer)
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(24);
  sphere->SetPhiResolution(24);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
}

// A sphere resting on a floor, occluded by the renderer's own SSAO with blur.
void AmbientOcclusion(vtkRenderer* renderer)
{
  AddSphere(renderer);
  vtkNew<vtkPlaneSource> floor;
  floor->SetOrigin(-1.0, -0.5, 1.0);
  floor->SetPoint1(1.0, -0.5, 1.0);
  floor->SetPoint2(-1.0, -0.5, -1.0);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(floor->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  renderer->GetActiveCamera()->Elevation(30.0);
  // Frame the scene so that the contact of the sphere with the floor is in view.
  renderer->ResetCamera();
  renderer->UseSSAOOn();
  renderer->SetSSAORadius(0.2);
  renderer->SetSSAOKernelSize(32);
  renderer->SSAOBlurOn();
}

void TranslucentSpheres(vtkRenderer* renderer)
{
  const double colors[3][3] = { { 1.0, 0.3, 0.2 }, { 0.2, 0.9, 0.3 }, { 0.3, 0.4, 1.0 } };
  for (int i = 0; i < 10; ++i)
  {
    vtkNew<vtkSphereSource> sphere;
    sphere->SetThetaResolution(24);
    sphere->SetPhiResolution(24);
    sphere->SetCenter(0.04 * (i - 5), 0.03 * (i % 3), 0.1 * (i - 5));
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputConnection(sphere->GetOutputPort());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    actor->GetProperty()->SetColor(colors[i % 3][0], colors[i % 3][1], colors[i % 3][2]);
    actor->GetProperty()->SetOpacity(0.08 + 0.01 * i);
    renderer->AddActor(actor);
  }
  renderer->SetBackground(0.1, 0.1, 0.1);
}

void TranslucentSpheresAroundOpaque(vtkRenderer* renderer)
{
  TranslucentSpheres(renderer);
  // The resolve drops the translucent fragments this square hides. It faces the camera: a
  // silhouette's steep depth slope rounds differently in the two shaders.
  vtkNew<vtkPlaneSource> square;
  square->SetOrigin(-0.2, -0.25, 0.05);
  square->SetPoint1(0.3, -0.25, 0.05);
  square->SetPoint2(-0.2, 0.25, 0.05);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(square->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.8, 0.2);
  renderer->AddActor(actor);
}

void PointCloud(vtkRenderer* renderer)
{
  // The mapper tests a point's depth and stores its color in two steps, so which of two points
  // of one pixel is kept differs from frame to frame, with either shader. This lattice puts each
  // point on a pixel of its own. It tilts through the sphere, which hides part of it.
  constexpr int side = 30;
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> verts;
  for (int j = 0; j < side; ++j)
  {
    for (int i = 0; i < side; ++i)
    {
      const double x = -0.8 + 1.6 * i / (side - 1);
      const double y = -0.8 + 1.6 * j / (side - 1);
      const vtkIdType id = points->InsertNextPoint(x, y, 0.6 * x);
      verts->InsertNextCell(1, &id);
    }
  }
  vtkNew<vtkPolyData> lattice;
  lattice->SetPoints(points);
  lattice->SetVerts(verts);
  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputData(lattice);
  elevation->SetLowPoint(0, -1, 0);
  elevation->SetHighPoint(0, 1, 0);
  vtkNew<vtkWebGPUComputePointCloudMapper> mapper;
  mapper->SetInputConnection(elevation->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  AddSphere(renderer);
}

void Cells(vtkRenderer* renderer, int representation)
{
  const double coordinates[][3] = { { -0.9, -0.9, 0 }, { -0.1, -0.9, 0 }, { -0.1, -0.6, 0 },
    { -0.6, -0.6, 0 }, { -0.6, -0.1, 0 }, { -0.9, -0.1, 0 }, { 0.1, -0.9, 0 }, { 0.9, -0.9, 0 },
    { 0.9, -0.3, 0 }, { 0.5, -0.1, 0 }, { 0.1, -0.3, 0 }, { -0.9, 0.1, 0 }, { -0.1, 0.1, 0 },
    { -0.1, 0.9, 0 }, { -0.9, 0.9, 0 }, { 0.1, 0.1, 0 }, { 0.9, 0.2, 0 }, { 0.4, 0.5, 0 },
    { 0.1, 0.9, 0 }, { 0.5, 0.7, 0 }, { 0.9, 0.9, 0 } };
  vtkNew<vtkPoints> points;
  for (const auto& coordinate : coordinates)
  {
    points->InsertNextPoint(coordinate);
  }
  vtkNew<vtkCellArray> polys;
  const vtkIdType lShape[] = { 0, 1, 2, 3, 4, 5 };
  const vtkIdType pentagon[] = { 6, 7, 7, 8, 9, 10 };
  const vtkIdType quad[] = { 11, 12, 13, 14 };
  const vtkIdType triangle[] = { 15, 16, 17 };
  polys->InsertNextCell(6, lShape);
  polys->InsertNextCell(6, pentagon);
  polys->InsertNextCell(4, quad);
  polys->InsertNextCell(3, triangle);
  vtkNew<vtkCellArray> lines;
  const vtkIdType polyline[] = { 18, 19, 20, 16 };
  lines->InsertNextCell(4, polyline);
  vtkNew<vtkCellArray> verts;
  const vtkIdType polyvertex[] = { 18, 19, 20 };
  verts->InsertNextCell(3, polyvertex);
  vtkNew<vtkPolyData> polyData;
  polyData->SetPoints(points);
  polyData->SetPolys(polys);
  polyData->SetLines(lines);
  polyData->SetVerts(verts);

  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(polyData);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetRepresentation(representation);
  actor->GetProperty()->SetEdgeVisibility(representation == VTK_SURFACE);
  actor->GetProperty()->SetEdgeColor(1, 1, 0);
  actor->GetProperty()->SetLineWidth(2);
  actor->GetProperty()->SetPointSize(4);
  renderer->AddActor(actor);
}

void AddBall(vtkRenderer* renderer, double x, double y, double z, double radius)
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetCenter(x, y, z);
  sphere->SetRadius(radius);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.5 + 0.1 * x, 0.5 + 0.1 * y, 0.8);
  renderer->AddActor(actor);
}

void FrustumCulling(vtkRenderer* renderer)
{
  renderer->GetCullers()->RemoveAllItems();
  vtkNew<vtkWebGPUComputeFrustumCuller> culler;
  renderer->GetCullers()->AddItem(culler);
  vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();
  for (int i = -2; i <= 2; ++i)
  {
    for (int j = -2; j <= 2; ++j)
    {
      AddBall(renderer, i, j, 0, 0.3);
    }
  }
  renderer->GetActiveCamera()->SetPosition(0, 0, 4);
  renderer->GetActiveCamera()->SetFocalPoint(0, 0, 0);
  renderer->ResetCameraClippingRange();
}

void OcclusionCulling(vtkRenderer* renderer)
{
  renderer->GetCullers()->RemoveAllItems();
  vtkNew<vtkWebGPUComputeOcclusionCuller> culler;
  renderer->GetRenderWindow()->Initialize();
  culler->SetRenderWindow(vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow()));
  renderer->GetCullers()->AddItem(culler);
  vtkWebGPURenderer::SafeDownCast(renderer)->UseRenderBundlesOff();
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-0.6, -0.6, 1);
  plane->SetPoint1(0.6, -0.6, 1);
  plane->SetPoint2(-0.6, 0.6, 1);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> occluder;
  occluder->SetMapper(mapper);
  renderer->AddActor(occluder);
  for (double x : { -0.3, 0.3 })
  {
    for (double y : { -0.3, 0.3 })
    {
      AddBall(renderer, x, y, -1, 0.15);
    }
  }
  AddBall(renderer, -1.2, 0, -1, 0.15);
  AddBall(renderer, 1.2, 0, -1, 0.15);
  renderer->GetActiveCamera()->SetPosition(0, 0, 5);
  renderer->GetActiveCamera()->SetFocalPoint(0, 0, 0);
  renderer->ResetCameraClippingRange();
}

// A filled quad, thin lines and an image: the context device's triangle, line and textured
// pipelines.
class ContextShapes : public vtkContextItem
{
public:
  static ContextShapes* New();
  vtkTypeMacro(ContextShapes, vtkContextItem);

  bool Paint(vtkContext2D* painter) override
  {
    painter->GetBrush()->SetColor(220, 90, 40, 255);
    painter->DrawQuad(10, 10, 70, 20, 60, 70, 15, 55);
    painter->GetPen()->SetColor(40, 170, 230, 255);
    painter->GetPen()->SetWidth(1);
    float lines[8] = { 5, 100, 60, 80, 60, 80, 115, 105 };
    painter->DrawLines(lines, 4);
    painter->DrawImage(70, 25, this->Image);
    return true;
  }

  vtkSmartPointer<vtkImageData> Image;
};
vtkStandardNewMacro(ContextShapes);

void Context2D(vtkRenderer* renderer)
{
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(16, 16, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  auto* texels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int j = 0; j < 16; ++j)
  {
    for (int i = 0; i < 16; ++i)
    {
      unsigned char* texel = texels + 4 * (16 * j + i);
      texel[0] = static_cast<unsigned char>(16 * i);
      texel[1] = static_cast<unsigned char>(16 * j);
      texel[2] = 160;
      texel[3] = 255;
    }
  }
  vtkNew<ContextShapes> shapes;
  shapes->Image = image;
  vtkNew<vtkContextActor> actor;
  actor->GetScene()->AddItem(shapes);
  renderer->AddActor(actor);
}

void Gradient(vtkRenderer* renderer, vtkViewport::GradientModes mode, bool dither)
{
  renderer->GradientBackgroundOn();
  renderer->SetBackground(0.1, 0.2, 0.6);
  renderer->SetBackground2(0.9, 0.7, 0.3);
  renderer->SetGradientMode(mode);
  renderer->SetDitherGradient(dither);
  AddSphere(renderer);
}

void Textured(vtkRenderer* renderer, bool premultiplied)
{
  constexpr int side = 32;
  vtkNew<vtkImageData> image;
  image->SetDimensions(side, side, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
  auto* scalars = vtkUnsignedCharArray::SafeDownCast(image->GetPointData()->GetScalars());
  for (int j = 0; j < side; ++j)
  {
    for (int i = 0; i < side; ++i)
    {
      // A checkerboard whose alpha ramps up the image shows how the texture covers the background.
      const bool odd = ((i / 4) + (j / 4)) % 2 != 0;
      const int alpha = 8 * j;
      int rgb[3] = { odd ? 230 : 40, 120, odd ? 40 : 200 };
      for (int& c : rgb)
      {
        c = premultiplied ? c * alpha / 255 : c;
      }
      const unsigned char tuple[4] = { static_cast<unsigned char>(rgb[0]),
        static_cast<unsigned char>(rgb[1]), static_cast<unsigned char>(rgb[2]),
        static_cast<unsigned char>(alpha) };
      scalars->SetTypedTuple(j * side + i, tuple);
    }
  }
  vtkNew<vtkTexture> texture;
  texture->SetInputData(image);
  texture->SetPremultipliedAlpha(premultiplied);
  renderer->TexturedBackgroundOn();
  renderer->SetBackgroundTexture(texture);
  renderer->SetBackground(0.1, 0.2, 0.6);
  AddSphere(renderer);
}

vtkSmartPointer<vtkImageData> Pattern(int face)
{
  constexpr int n = 32;
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(n, n, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto* pixels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int j = 0; j < n; ++j)
  {
    for (int i = 0; i < n; ++i)
    {
      unsigned char* pixel = pixels + 3 * (i + n * j);
      pixel[0] = static_cast<unsigned char>(8 * i);
      pixel[1] = static_cast<unsigned char>(8 * j);
      pixel[2] = static_cast<unsigned char>(((i / 4 + j / 4) % 2) ? 40 * face + 40 : 20);
    }
  }
  return image;
}

void Skybox(vtkRenderer* renderer, int projection, bool gamma)
{
  vtkNew<vtkTexture> texture;
  if (projection == vtkSkybox::Cube)
  {
    texture->CubeMapOn();
    for (int face = 0; face < 6; ++face)
    {
      texture->SetInputDataObject(face, Pattern(face));
    }
  }
  else
  {
    texture->SetInputData(Pattern(0));
  }
  texture->InterpolateOn();
  texture->RepeatOn();
  vtkNew<vtkSkybox> skybox;
  skybox->SetProjection(projection);
  skybox->SetGammaCorrect(gamma);
  skybox->SetFloorPlane(0.f, 1.f, 0.f, -1.f);
  skybox->SetTexture(texture);
  renderer->AddActor(skybox);
  AddSphere(renderer);
  renderer->ResetCamera();
  renderer->GetActiveCamera()->Azimuth(30);
  renderer->GetActiveCamera()->Elevation(projection == vtkSkybox::Floor ? -20 : 20);
}

struct Variant
{
  std::string Name;
  std::vector<std::string> Labels;
  std::function<void(vtkRenderer*)> Setup;
  bool OnScreen = false;
  int Frames = 1;
};
}

int TestSlangPassParity(int, char*[])
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  const auto dump = std::filesystem::temp_directory_path() / "TestSlangPassParity";
  std::filesystem::remove_all(dump);
#ifdef _WIN32
  _putenv_s("SLANGKIT_DUMP_DIR", dump.string().c_str());
#else
  setenv("SLANGKIT_DUMP_DIR", dump.string().c_str(), 1);
#endif

  vtkNew<vtkStringOutputWindow> output;
  vtkOutputWindow::SetInstance(output);

  using Modes = vtkViewport::GradientModes;
  const std::vector<Variant> variants = {
    // A renderer that covers its window clears with load operations. One that covers part of it
    // draws the background with the shader.
    { "solid background", { "Background" },
      [](vtkRenderer* renderer)
      {
        renderer->SetViewport(0, 0, 0.5, 1);
        renderer->SetBackground(0.2, 0.3, 0.4);
        AddSphere(renderer);
      } },
    { "vertical gradient", { "BackgroundQuad" },
      [](vtkRenderer* renderer) { Gradient(renderer, Modes::VTK_GRADIENT_VERTICAL, false); } },
    { "horizontal gradient", { "BackgroundQuad" },
      [](vtkRenderer* renderer) { Gradient(renderer, Modes::VTK_GRADIENT_HORIZONTAL, false); } },
    { "radial gradient to the farthest side", { "BackgroundQuad" }, [](vtkRenderer* renderer)
      { Gradient(renderer, Modes::VTK_GRADIENT_RADIAL_VIEWPORT_FARTHEST_SIDE, false); } },
    { "dithered radial gradient to the farthest corner", { "BackgroundQuad" },
      [](vtkRenderer* renderer)
      { Gradient(renderer, Modes::VTK_GRADIENT_RADIAL_VIEWPORT_FARTHEST_CORNER, true); } },
    { "textured background", { "BackgroundQuad" },
      [](vtkRenderer* renderer) { Textured(renderer, false); } },
    { "premultiplied textured background", { "BackgroundQuad" },
      [](vtkRenderer* renderer) { Textured(renderer, true); } },
    { "present and depth readback", { "ColorCopy", "DepthCopy" }, AddSphere, true },
    { "deep framebuffer resolve", { "DeepFramebufferResolve" }, TranslucentSpheres },
    { "screen-space ambient occlusion", { "SSAO", "SSAOCombine" }, AmbientOcclusion },
    { "context 2D", { "ContextDevice2D" }, Context2D },
    { "deep framebuffer resolve around opaque geometry", { "DeepFramebufferResolve" },
      TranslucentSpheresAroundOpaque },
    { "cells to triangles, lines and vertices", { "CellToGraphicsPrimitive" },
      [](vtkRenderer* renderer) { Cells(renderer, VTK_SURFACE); } },
    { "polygon edges to lines", { "CellToGraphicsPrimitive" },
      [](vtkRenderer* renderer) { Cells(renderer, VTK_WIREFRAME); } },
    { "cells to points", { "CellToGraphicsPrimitive" },
      [](vtkRenderer* renderer) { Cells(renderer, VTK_POINTS); } },
    { "frustum culling", { "FrustumCulling" }, FrustumCulling, false, 2 },
    { "occlusion culling",
      { "OcclusionCullingCopyDepthTexture", "OcclusionCullingDepthMipmaps",
        "OcclusionCullingPropsCulling" },
      OcclusionCulling, false, 3 },
    { "point cloud depth copies",
      { "PointCloudCopyDepthFromWindow", "PointCloudCopyDepthToWindow" }, PointCloud },
    { "cube skybox", { "Skybox" },
      [](vtkRenderer* renderer) { Skybox(renderer, vtkSkybox::Cube, false); } },
    { "sphere skybox with gamma correction", { "Skybox" },
      [](vtkRenderer* renderer) { Skybox(renderer, vtkSkybox::Sphere, true); } },
    { "stereo sphere skybox", { "Skybox" },
      [](vtkRenderer* renderer) { Skybox(renderer, vtkSkybox::StereoSphere, false); } },
    { "floor seen from below", { "Skybox" },
      [](vtkRenderer* renderer) { Skybox(renderer, vtkSkybox::Floor, false); } },
  };

  int result = EXIT_SUCCESS;
  for (const auto& variant : variants)
  {
    vtkNew<vtkRenderWindow> renWin;
    if (vtkWebGPURenderWindow::SafeDownCast(renWin) == nullptr)
    {
      return Fail("this test needs the WebGPU rendering backend");
    }
    renWin->SetSize(Size, Size);
    renWin->SetShowWindow(variant.OnScreen);
    renWin->SetUseOffScreenBuffers(!variant.OnScreen);
    vtkNew<vtkRenderer> renderer;
    renWin->AddRenderer(renderer);
    variant.Setup(renderer);

    const std::size_t mark = output->GetOutput().size();
    vtkNew<vtkUnsignedCharArray> wgsl, slang;
    std::vector<float> wgslDepth, slangDepth;
    int wgslProps = 0, slangProps = 0;
    vtkWebGPUShaderProperty::GlobalUseSlangOff();
    Grab(renWin, variant.Frames, wgsl, wgslDepth, wgslProps);
    vtkWebGPUShaderProperty::GlobalUseSlangOn();
    Grab(renWin, variant.Frames, slang, slangDepth, slangProps);
    vtkWebGPUShaderProperty::GlobalUseSlangOff();

    if (renderer->GetUseSSAO())
    {
      // A shader that left every pixel visible would match too, so the occlusion must show.
      vtkNew<vtkUnsignedCharArray> unoccluded;
      std::vector<float> unoccludedDepth;
      int unoccludedProps = 0;
      renderer->UseSSAOOff();
      Grab(renWin, variant.Frames, unoccluded, unoccludedDepth, unoccludedProps);
      renderer->UseSSAOOn();
      const double occluded = DifferingFraction(wgsl, unoccluded, 1);
      std::cout << variant.Name << ": " << 100 * occluded << "% of pixels occluded\n";
      if (occluded < 0.01)
      {
        result = Fail(
          variant.Name + ": only " + std::to_string(100 * occluded) + "% of pixels are occluded");
      }
    }

    if (wgslProps != slangProps)
    {
      result = Fail(variant.Name + ": " + std::to_string(slangProps) +
        " props rendered with Slang, " + std::to_string(wgslProps) + " with WGSL");
    }

    for (const auto& label : variant.Labels)
    {
      if (!std::filesystem::exists(dump / label))
      {
        result = Fail(variant.Name + ": " + label + " did not compile through Slang");
      }
    }
    const std::string messages = output->GetOutput().substr(mark);
    if (messages.find("Slang shading") != std::string::npos)
    {
      result = Fail(variant.Name + ": " + messages);
    }
    const double differing = DifferingFraction(wgsl, slang, 1);
    std::cout << variant.Name << ": " << 100 * differing << "% of pixels differ, " << wgslProps
              << " props rendered\n";
    if (differing > 0.001)
    {
      result = Fail(variant.Name + ": Slang differs from WGSL in " +
        std::to_string(100 * differing) + "% of pixels");
    }
    float depthDifference = 0.f;
    for (std::size_t i = 0; i < wgslDepth.size(); ++i)
    {
      depthDifference = std::max(depthDifference, std::abs(wgslDepth[i] - slangDepth[i]));
    }
    std::cout << variant.Name << ": depth differs by up to " << depthDifference << "\n";
    if (depthDifference > 1e-5f)
    {
      result = Fail(variant.Name + ": the depth read back with Slang differs by " +
        std::to_string(depthDifference));
    }
  }
  std::filesystem::remove_all(dump);
  return result;
}
