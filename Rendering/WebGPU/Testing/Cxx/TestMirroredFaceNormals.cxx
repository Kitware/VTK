// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// A surface without normals is lit with normals computed from its triangles, which face the
// eye, as in vtkOpenGLPolyDataMapper. A transform that mirrors, such as a scale of (-1, 1, 1),
// turns the triangles that face the eye into back faces: their computed normals must still
// face the eye, or a headlight leaves them black. A sphere centered at the origin, mirrored
// across the x = 0 plane, is the same sphere, so it must render like the sphere that isn't
// mirrored, in perspective and in parallel projection, in the WGSL and Slang shaders.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <cstdlib>
#include <iostream>

namespace
{
constexpr int Size = 200;

void Grab(vtkRenderWindow* renWin, vtkUnsignedCharArray* pixels)
{
  renWin->Render();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
}

// The fraction of pixels that differ by more than threshold in a color component.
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
}

int TestMirroredFaceNormals(int, char*[])
{
  {
    vtkNew<vtkRenderWindow> probe;
    if (vtkWebGPURenderWindow::SafeDownCast(probe) == nullptr)
    {
      std::cerr << "This test needs the WebGPU rendering backend.\n";
      return EXIT_FAILURE;
    }
  }

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(24);
  sphere->SetPhiResolution(16);
  sphere->Update();
  vtkNew<vtkPolyData> surface;
  surface->ShallowCopy(sphere->GetOutput());
  surface->GetPointData()->SetNormals(nullptr);

  vtkNew<vtkRenderWindow> renWin;
  renWin->SetMultiSamples(0);
  renWin->SetSize(Size, Size);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.1, 0.1, 0.15);
  renWin->AddRenderer(renderer);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputData(surface);
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(0.9, 0.9, 0.9);
  renderer->AddActor(actor);
  renderer->ResetCamera();
  auto* shaderProperty = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());

  const bool slang = vtkSlangShaderManager::IsSlangAvailable();
  if (!slang)
  {
    std::cout << "Slang is unavailable; testing the WGSL shader only.\n";
  }

  int failures = 0;
  for (int useSlang = 0; useSlang <= (slang ? 1 : 0); ++useSlang)
  {
    shaderProperty->SetUseSlang(useSlang != 0);
    for (int parallel = 0; parallel <= 1; ++parallel)
    {
      renderer->GetActiveCamera()->SetParallelProjection(parallel != 0);
      renderer->ResetCamera();
      vtkNew<vtkUnsignedCharArray> plain, mirrored;
      actor->SetScale(1, 1, 1);
      ::Grab(renWin, plain);
      actor->SetScale(-1, 1, 1);
      ::Grab(renWin, mirrored);
      const double differing = ::DifferingFraction(plain, mirrored, 8);
      const bool ok = differing <= 0.01;
      std::cout << (ok ? "PASS " : "FAIL ") << (useSlang ? "Slang" : "WGSL") << ", "
                << (parallel ? "parallel" : "perspective") << ": " << 100 * differing
                << "% of the pixels differ once mirrored\n";
      failures += ok ? 0 : 1;
    }
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
