// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// Arrays bound to a Slang customization's StructuredBuffer parameters
// (vtkWebGPUShaderProperty::SetSlangBuffer): float and unsigned int arrays are read by
// the hooks, a modified array is uploaded again, an array of another size replaces the
// buffer, and an implicit array is uploaded value by value.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkConstantArray.h"
#include "vtkFloatArray.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkTypeUInt32Array.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 100;

// Each cell's colour is a row of `palette` (three floats a row), chosen by `which`.
const char* Module = R"(
module buffer_colors;
import slangkit_hooks;
public struct BufferColors : IShaderHooks {
  StructuredBuffer<float> palette;
  StructuredBuffer<uint> which;
  public override void color(inout FragmentContext f) {
    uint row = which[f.cellId];
    f.diffuseColor = float3(palette[3 * row], palette[3 * row + 1], palette[3 * row + 2]);
  }
  public override void lit(inout FragmentContext f) {
    f.color = float4(f.diffuseColor, 1.f);
  }
};
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}

std::array<int, 3> Pixel(vtkRenderWindow* window, int x, int y)
{
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetPixelData(x, y, x, y, 1, pixels);
  return { pixels->GetValue(0), pixels->GetValue(1), pixels->GetValue(2) };
}

bool Is(const std::array<int, 3>& pixel, int r, int g, int b)
{
  return std::abs(pixel[0] - r) <= 1 && std::abs(pixel[1] - g) <= 1 && std::abs(pixel[2] - b) <= 1;
}

std::string Text(const std::array<int, 3>& pixel)
{
  return "(" + std::to_string(pixel[0]) + ", " + std::to_string(pixel[1]) + ", " +
    std::to_string(pixel[2]) + ")";
}
}

int TestSlangStorageBuffers(int, char*[])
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

  // Two cells: the left half of the window and the right half.
  vtkNew<vtkPlaneSource> plane;
  plane->SetResolution(2, 1);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0, 0, 0);
  renderer->AddActor(actor);
  window->AddRenderer(renderer);
  renderer->ResetCamera();
  renderer->GetActiveCamera()->Zoom(1.5);

  vtkNew<vtkFloatArray> palette;
  for (float value : { 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f })
  {
    palette->InsertNextValue(value);
  }
  vtkNew<vtkTypeUInt32Array> which;
  which->InsertNextValue(0);
  which->InsertNextValue(1);

  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->SetSlangModule(Module);
  property->SetSlangSpecialization("IShaderHooks", "BufferColors");
  property->SetSlangBuffer("hooks.palette", palette);
  property->SetSlangBuffer("hooks.which", which);
  if (property->GetNumberOfSlangBuffers() != 2 ||
    property->GetSlangBuffer("hooks.which") != which.GetPointer())
  {
    return Fail("the buffers are not listed");
  }

  const int left = Size / 4, right = 3 * Size / 4, middle = Size / 2;
  window->Render();
  if (!Is(Pixel(window, left, middle), 255, 0, 0) || !Is(Pixel(window, right, middle), 0, 255, 0))
  {
    return Fail("the cells are not the buffers' colours: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)));
  }

  // A modified array is uploaded again.
  which->SetValue(0, 2);
  which->Modified();
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 255) || !Is(Pixel(window, right, middle), 0, 255, 0))
  {
    return Fail("a modified array was not uploaded: left " + Text(Pixel(window, left, middle)));
  }

  // An array of another size makes a new buffer.
  vtkNew<vtkFloatArray> longer;
  for (float value : { 1.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 1.f, 1.f, 1.f, 1.f })
  {
    longer->InsertNextValue(value);
  }
  property->SetSlangBuffer("hooks.palette", longer);
  which->SetValue(1, 3);
  which->Modified();
  window->Render();
  if (!Is(Pixel(window, left, middle), 255, 0, 255) ||
    !Is(Pixel(window, right, middle), 255, 255, 255))
  {
    return Fail("a replaced array of another size was not bound: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)));
  }

  // An array that does not keep its values in one block (here an implicit one) is copied
  // value by value, without asking it for a pointer to them.
  vtkNew<vtkConstantArray<float>> constant;
  constant->ConstructBackend(0.5f);
  constant->SetNumberOfValues(12);
  vtkNew<vtkTest::ErrorObserver> observer;
  constant->AddObserver(vtkCommand::WarningEvent, observer);
  property->SetSlangBuffer("hooks.palette", constant);
  window->Render();
  if (observer->GetWarning())
  {
    return Fail("the implicit array warned: " + observer->GetWarningMessage());
  }
  if (!Is(Pixel(window, left, middle), 128, 128, 128) ||
    !Is(Pixel(window, right, middle), 128, 128, 128))
  {
    return Fail("an implicit array was not uploaded: left " + Text(Pixel(window, left, middle)) +
      ", right " + Text(Pixel(window, right, middle)) + " (expected grey)");
  }
  return EXIT_SUCCESS;
}
