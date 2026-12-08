// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkConeSource.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLFXAAFilter.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOutputWindow.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkSmartPointer.h"
#include "vtk_glad.h"

#include <atomic>
#include <cstdlib>
#include <iostream>

namespace
{

class InspectFXAAFilter : public vtkOpenGLFXAAFilter
{
public:
  static InspectFXAAFilter* New();
  vtkTypeMacro(InspectFXAAFilter, vtkOpenGLFXAAFilter);

  bool HasBenchmarkTimers() const
  {
    return this->PreparationTimer != nullptr || this->FXAATimer != nullptr;
  }

  void ExerciseProtectedHelpers()
  {
    this->StartTimeQuery(this->PreparationTimer);
    this->EndTimeQuery(this->PreparationTimer);
    this->StartTimeQuery(this->FXAATimer);
    this->EndTimeQuery(this->FXAATimer);
    this->PrintBenchmark();
  }

protected:
  InspectFXAAFilter() = default;
  ~InspectFXAAFilter() override = default;

private:
  InspectFXAAFilter(const InspectFXAAFilter&) = delete;
  void operator=(const InspectFXAAFilter&) = delete;
};

vtkStandardNewMacro(InspectFXAAFilter);

class CountingOutputWindow : public vtkOutputWindow
{
public:
  static CountingOutputWindow* New();
  vtkTypeMacro(CountingOutputWindow, vtkOutputWindow);

  void DisplayErrorText(const char* text) override
  {
    this->ErrorCount.fetch_add(1, std::memory_order_relaxed);
    std::cerr << "Unexpected VTK error: " << (text ? text : "") << "\n";
  }

  void DisplayWarningText(const char* text) override
  {
    this->WarningCount.fetch_add(1, std::memory_order_relaxed);
    std::cerr << "Unexpected VTK warning: " << (text ? text : "") << "\n";
  }

  void DisplayGenericWarningText(const char* text) override
  {
    this->WarningCount.fetch_add(1, std::memory_order_relaxed);
    std::cerr << "Unexpected VTK generic warning: " << (text ? text : "") << "\n";
  }

  int GetWarningCount() const { return this->WarningCount.load(std::memory_order_relaxed); }
  int GetErrorCount() const { return this->ErrorCount.load(std::memory_order_relaxed); }

protected:
  CountingOutputWindow() = default;
  ~CountingOutputWindow() override = default;

private:
  CountingOutputWindow(const CountingOutputWindow&) = delete;
  void operator=(const CountingOutputWindow&) = delete;

  std::atomic<int> WarningCount{ 0 };
  std::atomic<int> ErrorCount{ 0 };
};

vtkStandardNewMacro(CountingOutputWindow);

struct ScopedOutputWindow
{
  ScopedOutputWindow(vtkOutputWindow* window)
    : Previous(vtkOutputWindow::GetInstance())
  {
    vtkOutputWindow::SetInstance(window);
  }

  ~ScopedOutputWindow() { vtkOutputWindow::SetInstance(this->Previous); }

  vtkSmartPointer<vtkOutputWindow> Previous;
};

bool ClearGLErrors()
{
  bool hadError = false;
  while (glGetError() != GL_NO_ERROR)
  {
    hadError = true;
  }
  return hadError;
}

} // end anon namespace

int TestOpenGLFXAAFilter(int, char*[])
{
  vtkNew<CountingOutputWindow> outputWindow;
  ScopedOutputWindow scopedOutput(outputWindow);

  vtkNew<vtkRenderWindow> renWin;
  renWin->SetMultiSamples(0);
  renWin->SetOffScreenRendering(true);
  renWin->SetShowWindow(false);
  renWin->SetSize(64, 64);

  vtkNew<vtkOpenGLRenderer> renderer;
  vtkNew<vtkConeSource> cone;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(cone->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  renWin->AddRenderer(renderer);
  renWin->Render();
  renWin->MakeCurrent();
  ClearGLErrors();

  vtkNew<InspectFXAAFilter> fxaa;
#ifndef FXAA_BENCHMARK
  if (fxaa->HasBenchmarkTimers())
  {
    std::cerr << "FXAA filter allocated benchmark timers when FXAA_BENCHMARK is disabled.\n";
    return EXIT_FAILURE;
  }
#endif
  fxaa->ExerciseProtectedHelpers();
  fxaa->ReleaseGraphicsResources();

  renderer->UseFXAAOn();
  for (int i = 0; i < 3; ++i)
  {
    renWin->Render();
  }
  renWin->MakeCurrent();
  if (ClearGLErrors())
  {
    std::cerr << "OpenGL error after exercising vtkOpenGLFXAAFilter.\n";
    return EXIT_FAILURE;
  }

  renWin->Finalize();

  if (outputWindow->GetWarningCount() > 0 || outputWindow->GetErrorCount() > 0)
  {
    std::cerr << "Unexpected VTK diagnostics emitted (warnings=" << outputWindow->GetWarningCount()
              << ", errors=" << outputWindow->GetErrorCount() << ").\n";
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}
