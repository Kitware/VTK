// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSOADataArrayTemplate.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"
#include "vtk_glad.h"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{
#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

// std::sqrt is not constexpr in C++17. Newton iteration evaluates these positive
// SH normalization factors at compile time; 32 iterations suffice for their range.
constexpr double Sqrt(double value)
{
  double root = 1.0;
  for (int i = 0; i < 32; ++i)
  {
    root = 0.5 * (root + value / root);
  }
  return root;
}

// Normalization factors for the order-zero spherical harmonics:
// Y_1^0 = SH10*z, Y_2^0 = SH20*(3*z*z-1), Y_3^0 = SH30*z*(5*z*z-3).
constexpr double SH10 = Sqrt(3.0 / (4.0 * vtkMath::Pi()));
constexpr double SH20 = Sqrt(5.0 / (16.0 * vtkMath::Pi()));
constexpr double SH30 = Sqrt(7.0 / (16.0 * vtkMath::Pi()));

constexpr const char* SHNames[] = { "customSH1", "customSH2", "customSH3" };

// WebGL2 has no geometry shaders; the same SH checks run with instancing.
#if VTK_MODULE_vtkglad_GLES3
constexpr bool InstancingModes[] = { true };
#else
constexpr bool InstancingModes[] = { false, true };
#endif

// Initial scene: two coincident points at the origin, colored green (ID 0) and
// gray (ID 1). The Verts subset selects only ID 1. A Gaussian mapper with scale
// factor 0.2 and direct RGB colors feeds an unlit, non-emissive translucent actor.
// The renderer has a black background and a parallel camera focused on the
// origin, in a 64-by-64 window with multisampling disabled.
// Each check owns its scene so it does not depend on arrays or camera settings
// left by a preceding check, and adjusts this initial setup as needed.
struct Scene
{
  vtkNew<vtkPoints> Points;
  vtkNew<vtkCellArray> Vertices;
  vtkNew<vtkUnsignedCharArray> Colors;
  vtkNew<vtkPolyData> Data;
  vtkNew<vtkOpenGLPointGaussianMapper> Mapper;
  vtkNew<vtkActor> Actor;
  vtkNew<vtkRenderer> Renderer;
  vtkRenderWindow* Window;

  explicit Scene(vtkRenderWindow* window)
    : Window(window)
  {
    this->Points->InsertNextPoint(0, 0, 0);
    this->Points->InsertNextPoint(0, 0, 0);
    this->Data->SetPoints(this->Points);
    // Only the second point is visible. Instancing must fetch its attributes and
    // address the SH texture using the original point id, not the instance id.
    const vtkIdType visiblePoint = 1;
    this->Vertices->InsertNextCell(1, &visiblePoint);
    this->Data->SetVerts(this->Vertices);
    this->Colors->SetNumberOfComponents(3);
    this->Colors->InsertNextTuple3(0, 255, 0);
    this->Colors->InsertNextTuple3(128, 128, 128);
    this->Data->GetPointData()->SetScalars(this->Colors);

    this->Mapper->SetInputData(this->Data);
    this->Mapper->SetScaleFactor(0.2);
    this->Mapper->SetColorModeToDirectScalars();
    this->Mapper->EmissiveOff();
    this->Actor->SetMapper(this->Mapper);
    this->Actor->ForceTranslucentOn();
    this->Actor->GetProperty()->LightingOff();
    this->Renderer->AddActor(this->Actor);
    this->Renderer->SetBackground(0, 0, 0);
    this->Renderer->GetActiveCamera()->ParallelProjectionOn();
    this->Renderer->GetActiveCamera()->SetParallelScale(1);
    this->Renderer->GetActiveCamera()->SetFocalPoint(0, 0, 0);
    this->Window->AddRenderer(this->Renderer);
    this->Window->SetSize(64, 64);
    this->Window->SetMultiSamples(0);
  }

  ~Scene() { this->Window->RemoveRenderer(this->Renderer); }
};

// Check degree 1-3 SH colors along +/-Z in both rendering paths, including
// original point IDs in a Verts subset and graphics-resource recreation.
int TestSHDegrees(vtkRenderWindow* window)
{
  Scene scene(window);
  // Manual input selects arbitrary array names, independently for each degree.
  scene.Mapper->SetSHDegree1Array(SHNames[0]);
  scene.Mapper->SetSHDegree2Array(SHNames[1]);
  scene.Mapper->SetSHDegree3Array(SHNames[2]);
  for (int degree = 1; degree <= 3; ++degree)
  {
    vtkNew<vtkUnsignedCharArray> array;
    array->SetName(SHNames[degree - 1]);
    array->SetNumberOfComponents(3 * (2 * degree + 1));
    array->SetNumberOfTuples(2);
    array->FillValue(128);
    // For visible point ID 1, set the m=0 coefficient of degrees 1, 2,
    // and 3 in red, green, and blue. Byte 153 decodes to 0.2.
    array->SetComponent(1, 3 * degree + degree - 1, 153);
    scene.Data->GetPointData()->AddArray(array);
    for (const bool instancing : InstancingModes)
    {
      scene.Mapper->SetUseInstancing(instancing);
      for (const int sign : { -1, 1 })
      {
        scene.Renderer->GetActiveCamera()->SetPosition(0, 0, -4 * sign);
        scene.Renderer->ResetCameraClippingRange();
        scene.Window->Render();
        vtkNew<vtkWindowToImageFilter> capture;
        capture->SetInput(scene.Window);
        capture->ReadFrontBufferOff();
        capture->ShouldRerenderOff();
        capture->Update();
        constexpr double zero = 1.0 / 255.0; // The decoded value of an 8-bit 128.
        constexpr double coefficient = 0.2;  // The decoded value of an 8-bit 153.
        double expected[] = { 128.0 / 255, 128.0 / 255, 128.0 / 255 };
        for (int component = 0; component < 3; ++component)
        {
          expected[component] += SH10 * sign * (component == 0 ? coefficient : zero);
          if (degree >= 2)
          {
            expected[component] += 2 * SH20 * (component == 1 ? coefficient : zero);
          }
          if (degree >= 3)
          {
            expected[component] += 2 * SH30 * sign * (component == 2 ? coefficient : zero);
          }
          const double actual =
            capture->GetOutput()->GetScalarComponentAsDouble(32, 32, 0, component);
          if (!(std::abs(actual - expected[component] * 255) <= 3))
          {
            const int* windowSize = scene.Window->GetSize();
            const int* dimensions = capture->GetOutput()->GetDimensions();
            std::cerr << "SH pixel mismatch: degree=" << degree << ", instancing=" << instancing
                      << ", sign=" << sign << ", channel=" << component << ", actual=" << actual
                      << ", expected=" << expected[component] * 255
                      << ", sample=(32, 32), window size=(" << windowSize[0] << ", "
                      << windowSize[1] << "), image dimensions=(" << dimensions[0] << ", "
                      << dimensions[1] << ", " << dimensions[2] << ")" << std::endl;
            double model[4] = { 0, 0, 0, 1 }, world[4];
            scene.Points->GetPoint(1, model);
            scene.Actor->GetMatrix()->MultiplyPoint(model, world);
            scene.Renderer->SetWorldPoint(world);
            scene.Renderer->WorldToDisplay();
            const double* display = scene.Renderer->GetDisplayPoint();
            std::cerr << "Point 1 projected center=(" << display[0] << ", " << display[1] << ", "
                      << display[2] << ")" << std::endl;
          }
          CHECK(std::abs(actual - expected[component] * 255) <= 3);
        }
      }
      scene.Mapper->ReleaseGraphicsResources(scene.Window);
    }
  }
  return EXIT_SUCCESS;
}

// Check that clearing a manual selection disables SH, non-AOS unsigned-char
// arrays are accepted, higher degrees require preceding degrees, and invalid
// component counts, tuple counts, or types are rejected before packing the GPU
// texture. Each rejected input keeps base RGB.
int TestSHArraySelection(vtkRenderWindow* window, bool instancing)
{
  Scene scene(window);
  scene.Mapper->SetUseInstancing(instancing);
  scene.Renderer->GetActiveCamera()->SetPosition(0, 0, 4);
  auto centerRed = [&]()
  {
    scene.Window->Render();
    vtkNew<vtkWindowToImageFilter> capture;
    capture->SetInput(scene.Window);
    capture->ReadFrontBufferOff();
    capture->ShouldRerenderOff();
    capture->Update();
    return capture->GetOutput()->GetScalarComponentAsDouble(32, 32, 0, 0);
  };
  const double base = centerRed();
  vtkNew<vtkUnsignedCharArray> sh;
  sh->SetName("selectedSH");
  sh->SetNumberOfComponents(9);
  sh->SetNumberOfTuples(2);
  sh->FillValue(128);
  sh->SetComponent(1, 3, 230);
  scene.Data->GetPointData()->AddArray(sh);
  scene.Mapper->SetSHDegree1Array("selectedSH");
  const double shRed = centerRed();
  CHECK(std::abs(shRed - base) > 20);
  vtkNew<vtkSOADataArrayTemplate<unsigned char>> soa;
  soa->SetName("soaSH");
  soa->SetNumberOfComponents(9);
  soa->SetNumberOfTuples(2);
  soa->FillValue(128);
  soa->SetComponent(1, 3, 230);
  scene.Data->GetPointData()->AddArray(soa);
  scene.Mapper->SetSHDegree1Array("soaSH");
  CHECK(centerRed() == shRed);
  scene.Mapper->SetSHDegree1Array(nullptr);
  CHECK(std::abs(centerRed() - base) < 3);

  vtkNew<vtkUnsignedCharArray> degree2;
  degree2->SetName("onlyDegree2");
  degree2->SetNumberOfComponents(15);
  degree2->SetNumberOfTuples(2);
  degree2->FillValue(230);
  scene.Data->GetPointData()->AddArray(degree2);
  scene.Mapper->SetSHDegree2Array("onlyDegree2");
  CHECK(std::abs(centerRed() - base) < 3);
  scene.Mapper->SetSHDegree2Array(nullptr);

  scene.Mapper->SetSHDegree1Array("selectedSH");
  sh->SetNumberOfComponents(3);
  sh->Modified();
  CHECK(std::abs(centerRed() - base) < 3);
  sh->SetNumberOfComponents(9);
  sh->SetNumberOfTuples(1);
  sh->Modified();
  CHECK(std::abs(centerRed() - base) < 3);
  vtkNew<vtkFloatArray> wrongType;
  wrongType->SetName("selectedSH");
  wrongType->SetNumberOfComponents(9);
  wrongType->SetNumberOfTuples(2);
  wrongType->FillValue(230);
  scene.Data->GetPointData()->AddArray(wrongType);
  CHECK(std::abs(centerRed() - base) < 3);
  return EXIT_SUCCESS;
}

// Check per-splat perspective rays, camera translation without rotation, parallel
// projection, and translated, rotated, nonuniformly scaled actors in both paths.
int TestViewingRays(vtkRenderWindow* window)
{
  Scene scene(window);
  scene.Mapper->SetSHDegree1Array(SHNames[0]);
  vtkNew<vtkUnsignedCharArray> array;
  array->SetName(SHNames[0]);
  array->SetNumberOfComponents(9);
  array->SetNumberOfTuples(2);
  array->FillValue(128);
  for (int id = 0; id < 2; ++id)
  {
    for (int coefficient = 0; coefficient < 3; ++coefficient)
    {
      array->SetComponent(id, 3 * coefficient + 2 - coefficient, 230);
    }
  }
  scene.Data->GetPointData()->AddArray(array);
  scene.Points->SetPoint(0, -1.5, 0, 0);
  scene.Points->SetPoint(1, 1.5, 0, 0);
  scene.Points->Modified();
  scene.Colors->SetTuple3(0, 128, 128, 128);
  scene.Colors->Modified();
  scene.Vertices->Reset();
  for (vtkIdType id : { 0, 1 })
  {
    scene.Vertices->InsertNextCell(1, &id);
  }
  scene.Vertices->Modified();
  scene.Mapper->SetScaleFactor(0.35);
  scene.Renderer->UseOITOff();
  scene.Window->SetSize(257, 257);
  auto* camera = scene.Renderer->GetActiveCamera();
  camera->SetViewAngle(90);
  camera->SetParallelScale(4);
  for (bool instancing : InstancingModes)
  {
    scene.Mapper->SetUseInstancing(instancing);
    for (bool parallel : { false, true })
    {
      camera->SetParallelProjection(parallel);
      for (bool transformed : { false, true })
      {
        scene.Actor->SetPosition(
          transformed ? 0.25 : 0, transformed ? 0.2 : 0, transformed ? -0.3 : 0);
        scene.Actor->SetOrientation(0, 0, transformed ? 30 : 0);
        scene.Actor->SetScale(transformed ? 1.2 : 1, transformed ? 0.7 : 1, transformed ? 1.5 : 1);
        vtkNew<vtkMatrix4x4> inverse;
        vtkMatrix4x4::Invert(scene.Actor->GetMatrix(), inverse);
        for (bool translated : { false, true })
        {
          const double x = translated ? 1.0 : 0.0, y = translated ? 0.25 : 0.0;
          camera->SetPosition(x, y, 4);
          camera->SetFocalPoint(x, y, 0);
          scene.Renderer->ResetCameraClippingRange();
          scene.Window->Render();
          vtkNew<vtkWindowToImageFilter> capture;
          capture->SetInput(scene.Window);
          capture->ReadFrontBufferOff();
          capture->ShouldRerenderOff();
          capture->Update();
          for (vtkIdType id : { 0, 1 })
          {
            double model[4] = { 0, 0, 0, 1 }, world[4];
            scene.Points->GetPoint(id, model);
            scene.Actor->GetMatrix()->MultiplyPoint(model, world);
            scene.Renderer->SetWorldPoint(world);
            scene.Renderer->WorldToDisplay();
            const double* display = scene.Renderer->GetDisplayPoint();
            const int px = static_cast<int>(std::lround(display[0] - 0.5));
            const int py = static_cast<int>(std::lround(display[1] - 0.5));
            double ray[4] = { 0, 0, -1, 0 };
            if (parallel)
            {
              inverse->MultiplyPoint(ray, ray);
            }
            else
            {
              double eye[4] = { x, y, 4, 1 };
              inverse->MultiplyPoint(eye, eye);
              for (int c = 0; c < 3; ++c)
              {
                ray[c] = model[c] - eye[c];
              }
            }
            vtkMath::Normalize(ray);
            // Real degree-one SH basis: (-C*y, C*z, -C*x). All remaining
            // coefficient channels decode to 1/255, rather than exactly zero.
            const double basis[] = { -SH10 * ray[1], SH10 * ray[2], -SH10 * ray[0] };
            for (int c = 0; c < 3; ++c)
            {
              double expected = 128.0 / 255;
              for (int i = 0; i < 3; ++i)
              {
                const double coefficient = (c == 2 - i ? 230.0 : 128.0) * 2 / 255 - 1;
                expected += basis[i] * coefficient;
              }
              const double actual = capture->GetOutput()->GetScalarComponentAsDouble(px, py, 0, c);
              CHECK(std::abs(actual - expected * 255) <= 3);
            }
          }
        }
      }
    }
  }
  return EXIT_SUCCESS;
}
}

int TestPointGaussianMapperSphericalHarmonics(int, char*[])
{
  // Reuse the window so WebGL keeps one context and its matching VTK state cache
  // on the browser canvas. Each check still creates independent scene objects.
  vtkNew<vtkRenderWindow> window;
  // Preserve the requested pixel dimensions despite native window size constraints.
  window->OffScreenRenderingOn();
  CHECK(TestSHDegrees(window) == EXIT_SUCCESS);
  CHECK(TestViewingRays(window) == EXIT_SUCCESS);
  for (const bool instancing : InstancingModes)
  {
    CHECK(TestSHArraySelection(window, instancing) == EXIT_SUCCESS);
  }
  return EXIT_SUCCESS;
}
