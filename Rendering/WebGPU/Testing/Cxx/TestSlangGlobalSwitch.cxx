// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty2D.h"
#include "vtkRegularPolygonSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkTesting.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 100;

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

void Grab(vtkRenderWindow* renWin, vtkUnsignedCharArray* pixels)
{
  renWin->Render();
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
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

void CountBundles(const std::filesystem::path& dump, int& surface, int& twoD)
{
  surface = twoD = 0;
  if (!std::filesystem::exists(dump))
  {
    return;
  }
  for (const auto& entry : std::filesystem::directory_iterator(dump))
  {
    const std::string name = entry.path().filename().string();
    if (name.find("PolyDataMapper2D") != std::string::npos)
    {
      ++twoD;
    }
    else if (name.find("PolyDataMapper") != std::string::npos)
    {
      ++surface;
    }
  }
}
}

int TestSlangGlobalSwitch(int, char*[])
{
  vtkNew<vtkRenderWindow> renWin;
  if (vtkWebGPURenderWindow::SafeDownCast(renWin) == nullptr)
  {
    return Fail("this test needs the WebGPU rendering backend");
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  const auto dump = std::filesystem::temp_directory_path() / "TestSlangGlobalSwitch";
  std::filesystem::remove_all(dump);
#ifdef _WIN32
  _putenv_s("SLANGKIT_DUMP_DIR", dump.string().c_str());
#else
  setenv("SLANGKIT_DUMP_DIR", dump.string().c_str(), 1);
#endif
  vtkWebGPUShaderProperty::GlobalUseSlangOff();

  renWin->SetSize(Size, Size);
  renWin->SetShowWindow(false);
  renWin->SetUseOffScreenBuffers(true);
  vtkNew<vtkRenderer> renderer;
  renWin->AddRenderer(renderer);

  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);

  vtkNew<vtkRegularPolygonSource> square;
  square->SetNumberOfSides(4);
  square->SetCenter(20, 20, 0);
  square->SetRadius(12);
  vtkNew<vtkPolyDataMapper2D> mapper2D;
  mapper2D->SetInputConnection(square->GetOutputPort());
  vtkNew<vtkActor2D> actor2D;
  actor2D->SetMapper(mapper2D);
  actor2D->GetProperty()->SetColor(1, 0.5, 0);
  renderer->AddViewProp(actor2D);

  vtkNew<vtkUnsignedCharArray> wgsl, slang, back;
  Grab(renWin, wgsl);
  int surface = 0, twoD = 0;
  CountBundles(dump, surface, twoD);
  if (surface != 0 || twoD != 0)
  {
    return Fail("Slang compiled with the global switch off");
  }

  vtkWebGPUShaderProperty::GlobalUseSlangOn();
  if (!vtkWebGPUShaderProperty::GetGlobalUseSlang())
  {
    return Fail("GetGlobalUseSlang does not return the switch");
  }
  Grab(renWin, slang);
  CountBundles(dump, surface, twoD);
  if (surface == 0 || twoD == 0)
  {
    return Fail("turning the global switch on did not rebuild with Slang (surface " +
      std::to_string(surface) + ", 2D " + std::to_string(twoD) + ")");
  }
  const double differing = DifferingFraction(wgsl, slang, 1);
  if (differing > 0.001)
  {
    return Fail("Slang differs from WGSL in " + std::to_string(100 * differing) + "% of pixels");
  }

  vtkWebGPUShaderProperty::GlobalUseSlangOff();
  std::filesystem::remove_all(dump);
  Grab(renWin, back);
  CountBundles(dump, surface, twoD);
  if (surface != 0 || twoD != 0)
  {
    return Fail("turning the global switch off did not rebuild with WGSL");
  }
  if (DifferingFraction(wgsl, back, 1) > 0.001)
  {
    return Fail("the WGSL image changed after a Slang round trip");
  }
  std::filesystem::remove_all(dump);
  return EXIT_SUCCESS;
}
