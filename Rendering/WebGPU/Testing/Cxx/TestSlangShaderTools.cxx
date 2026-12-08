// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSphereSource.h"
#include "vtkTesting.h"
#include "vtkUniforms.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace
{
constexpr int Size = 100;

const char* Module = R"(
module tool_hooks;
import slangkit_hooks;
import tint_library;
public struct Tinted : IShaderHooks {
  [Range(0, 2)] [Label("Tint")] float3 tint;
  public override void color(inout FragmentContext f) {
    f.diffuseColor = libraryTint(tint);
    f.ambientColor = float3(0.f);
    f.specularColor = float3(0.f);
  }
};
)";

const char* Library = R"(
module tint_library;
public float3 libraryTint(float3 tint) { return tint.zyx; }
)";

int Fail(const std::string& what)
{
  std::cerr << "FAILED: " << what << "\n";
  return EXIT_FAILURE;
}
}

int TestSlangShaderTools(int, char*[])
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

  const std::string source = vtkWebGPUPolyDataMapper::GetSlangShaderSource();
  if (source.find("vertexMain") == std::string::npos ||
    source.find("shadeSurface(shading, hookBlock.hooks") == std::string::npos)
  {
    return Fail("GetSlangShaderSource does not return the shaders");
  }

  const auto modules = vtkSlangShaderManager::GetLibraryModules();
  if (std::find(modules.begin(), modules.end(), "slangkit_hooks") == modules.end() ||
    vtkSlangShaderManager::GetLibraryModuleSource("slangkit_hooks").find("IShaderHooks") ==
      std::string::npos)
  {
    return Fail("the library modules are not listed");
  }

  const auto temp = std::filesystem::temp_directory_path() / "TestSlangShaderTools";
  std::filesystem::remove_all(temp);
  if (!vtkSlangShaderManager::WriteLibraryModules((temp / "library").string()) ||
    !std::filesystem::exists(temp / "library" / "slangkit_hooks.slang"))
  {
    return Fail("the library modules were not written");
  }
  std::filesystem::create_directories(temp / "imports");
  std::ofstream(temp / "imports" / "tint_library.slang") << Library;
  std::ofstream(temp / "tool_hooks.slang") << Module;

  const std::string dump = (temp / "dump").string();
#ifdef _WIN32
  _putenv_s("SLANGKIT_DUMP_DIR", dump.c_str());
#else
  setenv("SLANGKIT_DUMP_DIR", dump.c_str(), 1);
#endif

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

  auto* property = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  if (!property->LoadSlangModule((temp / "tool_hooks.slang").string().c_str()))
  {
    return Fail("LoadSlangModule failed");
  }
  property->AddSlangSearchPath((temp / "imports").string().c_str());
  property->SetSlangSpecialization("IShaderHooks", "Tinted");
  const float red[3] = { 1.f, 0.f, 0.f };
  property->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", red);
  renWin->Render();

  vtkNew<vtkUnsignedCharArray> pixels;
  renWin->GetPixelData(0, 0, Size - 1, Size - 1, 1, pixels);
  const vtkIdType center = (Size / 2 * Size + Size / 2) * pixels->GetNumberOfComponents();
  if (!(pixels->GetValue(center + 2) > 100 && pixels->GetValue(center) < 40))
  {
    return Fail("a module importing from a search path did not render (expected blue)");
  }

  auto* wgpuActor = vtkWebGPUActor::SafeDownCast(actor);
  bool listed = false;
  for (int i = 0; i < wgpuActor->GetNumberOfSlangParameters(); ++i)
  {
    listed |= wgpuActor->GetSlangParameterName(i) == "hooks.tint" &&
      wgpuActor->GetSlangParameterType(i) == "float3" &&
      wgpuActor->GetSlangParameterAttributes(i) == "Range(0, 2) Label(Tint)";
  }
  if (!listed)
  {
    return Fail("the parameter hooks.tint was not listed with its type and attributes");
  }
  const std::string schema = wgpuActor->GetSlangParameterSchema();
  if (schema.find(R"("name": "hooks.tint", "type": "float3")") == std::string::npos ||
    schema.find(R"({"name": "Range", "arguments": ["0", "2"]})") == std::string::npos)
  {
    return Fail("the parameter schema does not describe hooks.tint:\n" + schema);
  }

  bool dumped = false;
  for (const auto& entry : std::filesystem::directory_iterator(dump))
  {
    if (entry.path().filename().string().find("GFX_PIPELINE_TRIANGLES") != std::string::npos)
    {
      std::ifstream options(entry.path() / "options.txt");
      const std::string text((std::istreambuf_iterator<char>(options)), {});
      dumped = text.find("specialize IShaderHooks=Tinted") != std::string::npos &&
        std::filesystem::exists(entry.path() / "program.slang");
    }
  }
  if (!dumped)
  {
    return Fail("SLANGKIT_DUMP_DIR did not dump the shaders");
  }
  std::filesystem::remove_all(temp);
  return EXIT_SUCCESS;
}
