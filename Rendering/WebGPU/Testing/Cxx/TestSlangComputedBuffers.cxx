// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// A storage buffer a compute entry point of the Slang module fills
// (vtkWebGPUShaderProperty::SetSlangComputedBuffer) from an array's buffer, read by the
// hooks: computed before the draw, and again when its input is modified, when what it is
// computed with changed while an input was missing, and when a search path is replaced.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCommand.h"
#include "vtkFloatArray.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 100;

// `inverted` (three floats a cell) is 1 - `source`, computed on the GPU, one thread a
// cell; the hooks colour each cell by it.
const char* Module = R"(
module computed_colors;
import slangkit_hooks;
import vtk_compute;

StructuredBuffer<float> source;
RWStructuredBuffer<float> inverted;

[shader("compute")]
[numthreads(64, 1, 1)]
void invert(uint3 id : SV_DispatchThreadID)
{
  const uint c = vtkComputeThreadIndex(id);
  if (c >= vtkComputeThreadCount())
  {
    return;
  }
  for (uint k = 0; k < 3; ++k)
  {
    inverted[3 * c + k] = 1.f - source[3 * c + k];
  }
}

public struct ComputedColors : IShaderHooks {
  StructuredBuffer<float> inverted;
  public override void color(inout FragmentContext f) {
    uint c = f.cellId;
    f.diffuseColor = float3(inverted[3 * c], inverted[3 * c + 1], inverted[3 * c + 2]);
  }
  public override void lit(inout FragmentContext f) {
    f.color = float4(f.diffuseColor, 1.f);
  }
};
)";

// The same, `inverted` being gain() - `source`, gain() from a module of a search path.
const char* GainModule = R"(
module computed_gain_colors;
import slangkit_hooks;
import vtk_compute;
import compute_gain;

StructuredBuffer<float> source;
RWStructuredBuffer<float> inverted;

[shader("compute")]
[numthreads(64, 1, 1)]
void invert(uint3 id : SV_DispatchThreadID)
{
  const uint c = vtkComputeThreadIndex(id);
  if (c >= vtkComputeThreadCount())
  {
    return;
  }
  for (uint k = 0; k < 3; ++k)
  {
    inverted[3 * c + k] = gain() - source[3 * c + k];
  }
}

public struct ComputedColors : IShaderHooks {
  StructuredBuffer<float> inverted;
  public override void color(inout FragmentContext f) {
    uint c = f.cellId;
    f.diffuseColor = float3(inverted[3 * c], inverted[3 * c + 1], inverted[3 * c + 2]);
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

int TestSlangComputedBuffers(int, char*[])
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

  vtkNew<vtkFloatArray> source;
  for (float value : { 1.f, 0.f, 0.f, 0.f, 0.f, 1.f })
  {
    source->InsertNextValue(value);
  }
  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  property->SetSlangModule(Module);
  property->SetSlangSpecialization("IShaderHooks", "ComputedColors");
  // One thread: the first cell only.
  property->SetSlangComputedBuffer("hooks.inverted", "invert", 6, 1);
  if (property->GetNumberOfSlangComputedBuffers() != 1 ||
    std::string(property->GetNthSlangComputedBufferEntryPoint(0)) != "invert" ||
    property->GetNthSlangComputedBufferNumberOfValues(0) != 6 ||
    property->GetNthSlangComputedBufferNumberOfThreads(0) != 1)
  {
    return Fail("the computed buffer is not listed");
  }

  // Its input not set yet: the actor warns, and draws without the customization.
  vtkNew<vtkTest::ErrorObserver> observer;
  actor->AddObserver(vtkCommand::WarningEvent, observer);
  window->Render();
  if (!observer->GetWarning() ||
    observer->GetWarningMessage().find("names no buffer of the property") == std::string::npos)
  {
    return Fail("a missing input was not reported");
  }
  observer->Clear();

  // Set afterwards, it is found: the first cell's colour computed, the second left as the
  // new buffer's zeros by the one thread asked for (the dispatch runs 64).
  property->SetSlangBuffer("hooks.source", source);
  const int left = Size / 4, right = 3 * Size / 4, middle = Size / 2;
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 255, 255) || !Is(Pixel(window, right, middle), 0, 0, 0))
  {
    return Fail("an input set after a first try, with one thread: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)) +
      " (expected cyan, black)");
  }

  // Two threads, nothing else changed: computed again.
  property->SetSlangComputedBuffer("hooks.inverted", "invert", 6, 2);
  window->Render();
  // Red becomes cyan, blue becomes yellow.
  if (!Is(Pixel(window, left, middle), 0, 255, 255) ||
    !Is(Pixel(window, right, middle), 255, 255, 0))
  {
    return Fail("the cells are not the computed colours: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)));
  }

  // A modified input is uploaded and the buffer computed again.
  source->SetValue(1, 1.f);
  source->Modified();
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 255) || !Is(Pixel(window, right, middle), 255, 255, 0))
  {
    return Fail("the buffer was not computed again after its input changed: left " +
      Text(Pixel(window, left, middle)));
  }

  // A new size (a new buffer, of zeros) and one thread: the second cell is left black.
  property->SetSlangComputedBuffer("hooks.inverted", "invert", 9, 1);
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 255) || !Is(Pixel(window, right, middle), 0, 0, 0))
  {
    return Fail("a new size with one thread: left " + Text(Pixel(window, left, middle)) +
      ", right " + Text(Pixel(window, right, middle)) + " (expected blue, black)");
  }
  // Two threads asked for while the input is missing: nothing is computed then, so it is
  // once the input is back, although the input itself did not change.
  property->SetSlangBuffer("hooks.source", nullptr);
  property->SetSlangComputedBuffer("hooks.inverted", "invert", 9, 2);
  window->Render();
  if (!observer->GetWarning())
  {
    return Fail("a removed input was not reported");
  }
  observer->Clear();
  property->SetSlangBuffer("hooks.source", source);
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 255) || !Is(Pixel(window, right, middle), 255, 255, 0))
  {
    return Fail("the thread count changed while the input was missing is not computed once "
                "it is back: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)) +
      " (expected blue, yellow)");
  }

  // One search path replaced by another, as many as before: the entry point is compiled
  // against the new one. gain() is 1 in the first and 0.5 in the second.
  const auto temp = std::filesystem::temp_directory_path() / "TestSlangComputedBuffers";
  std::filesystem::remove_all(temp);
  std::filesystem::create_directories(temp / "one");
  std::filesystem::create_directories(temp / "half");
  std::ofstream(temp / "one" / "compute_gain.slang")
    << "module compute_gain;\npublic float gain() { return 1.f; }\n";
  std::ofstream(temp / "half" / "compute_gain.slang")
    << "module compute_gain;\npublic float gain() { return 0.5f; }\n";
  property->SetSlangModule(GainModule);
  property->AddSlangSearchPath((temp / "one").string().c_str());
  property->SetSlangComputedBuffer("hooks.inverted", "invert", 6, 2);
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 255) || !Is(Pixel(window, right, middle), 255, 255, 0))
  {
    return Fail("a gain of 1 from a search path: left " + Text(Pixel(window, left, middle)) +
      ", right " + Text(Pixel(window, right, middle)) + " (expected blue, yellow)");
  }
  property->RemoveAllSlangSearchPaths();
  property->AddSlangSearchPath((temp / "half").string().c_str());
  window->Render();
  if (!Is(Pixel(window, left, middle), 0, 0, 128) || !Is(Pixel(window, right, middle), 128, 128, 0))
  {
    return Fail("a replaced search path is not compiled against: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)) +
      " (expected half blue, half yellow)");
  }
  property->RemoveAllSlangSearchPaths();
  property->SetSlangModule(Module);
  std::filesystem::remove_all(temp);

  // Removed: the hooks' buffer is then an ordinary array again.
  property->SetSlangComputedBuffer("hooks.inverted", nullptr, 0, 0);
  if (property->GetNumberOfSlangComputedBuffers() != 0)
  {
    return Fail("a null entry point did not remove the computed buffer");
  }
  vtkNew<vtkFloatArray> fixed;
  for (float value : { 0.f, 1.f, 0.f, 1.f, 0.f, 1.f })
  {
    fixed->InsertNextValue(value);
  }
  property->SetSlangBuffer("hooks.inverted", fixed);
  window->Render();
  if (observer->GetWarning())
  {
    return Fail("unexpected warning: " + observer->GetWarningMessage());
  }
  if (!Is(Pixel(window, left, middle), 0, 255, 0) || !Is(Pixel(window, right, middle), 255, 0, 255))
  {
    return Fail("an array in place of the computed buffer was not bound: left " +
      Text(Pixel(window, left, middle)) + ", right " + Text(Pixel(window, right, middle)));
  }
  return EXIT_SUCCESS;
}
