// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkMapper.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPlaneSource.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkSelection.h"
#include "vtkSmartPointer.h"
#include "vtkTriangleFilter.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace
{
// Records, for every triangle fragment shader the mapper generates, whether it
// writes the fragment depth.
class DepthRecordingMapper : public vtkWebGPUPolyDataMapper
{
public:
  static DepthRecordingMapper* New();
  vtkTypeMacro(DepthRecordingMapper, vtkWebGPUPolyDataMapper);

  std::vector<bool> TakeDepthWrites() { return std::exchange(this->DepthWrites, {}); }
  bool SawHomogeneousTriangles = false;
  bool SawMixedTriangles = false;
  // A pipeline that writes the fragment depth whatever the superclass decides, as in a
  // subclass that has its own shader code for it.
  GraphicsPipelineType DepthPipeline = GFX_PIPELINE_NB_TYPES;

protected:
  bool UsesFragmentDepth(
    GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer, vtkWebGPUActor* actor) override
  {
    return pipelineType == this->DepthPipeline ||
      this->Superclass::UsesFragmentDepth(pipelineType, renderer, actor);
  }

  void ApplyShaderReplacements(GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer,
    vtkWebGPUActor* actor, std::string& vss, std::string& fss) override
  {
    this->Superclass::ApplyShaderReplacements(pipelineType, renderer, actor, vss, fss);
    if (pipelineType == GFX_PIPELINE_TRIANGLES ||
      pipelineType == GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE)
    {
      (pipelineType == GFX_PIPELINE_TRIANGLES ? this->SawMixedTriangles
                                              : this->SawHomogeneousTriangles) = true;
      this->DepthWrites.push_back(fss.find("@builtin(frag_depth)") != std::string::npos);
    }
  }

private:
  std::vector<bool> DepthWrites;
};
vtkStandardNewMacro(DepthRecordingMapper);

struct RestoreCoincidentTopology
{
  int Mode = vtkMapper::GetResolveCoincidentTopology();
  double Factor = 0;
  double Units = 0;
  double ZShift = vtkMapper::GetResolveCoincidentTopologyZShift();

  RestoreCoincidentTopology()
  {
    vtkMapper::GetResolveCoincidentTopologyPolygonOffsetParameters(this->Factor, this->Units);
  }

  ~RestoreCoincidentTopology()
  {
    vtkMapper::SetResolveCoincidentTopology(this->Mode);
    vtkMapper::SetResolveCoincidentTopologyPolygonOffsetParameters(this->Factor, this->Units);
    vtkMapper::SetResolveCoincidentTopologyZShift(this->ZShift);
  }
};

bool Check(bool bundles, bool triangulate, bool otherVariantWritesDepth,
  bool& sawHomogeneousTriangles, bool& sawMixedTriangles)
{
  vtkMapper::SetResolveCoincidentTopologyToOff();
  vtkMapper::SetResolveCoincidentTopologyPolygonOffsetParameters(0, 0);

  vtkNew<vtkRenderWindow> window;
  if (!vtkWebGPURenderWindow::SafeDownCast(window))
  {
    std::cerr << "This test requires the WebGPU backend.\n";
    return false;
  }
  window->SetShowWindow(false);
  window->SetUseOffScreenBuffers(true);
  window->SetMultiSamples(0);
  window->SetSize(128, 128);

  vtkNew<vtkWebGPURenderer> renderer;
  renderer->SetUseRenderBundles(bundles);
  renderer->UseDeepFramebufferTransparencyOff();
  window->AddRenderer(renderer);

  vtkNew<vtkPlaneSource> plane;
  vtkNew<vtkTriangleFilter> triangles;
  triangles->SetInputConnection(plane->GetOutputPort());
  vtkNew<DepthRecordingMapper> mapper;
  mapper->SetInputConnection(triangulate ? triangles->GetOutputPort() : plane->GetOutputPort());
  if (otherVariantWritesDepth)
  {
    // Triangles alone use the homogeneous pipeline and the quads the mixed one. The
    // pipeline that is not drawn must not hide the changes of the one that is.
    mapper->DepthPipeline = triangulate
      ? vtkWebGPUPolyDataMapper::GFX_PIPELINE_TRIANGLES
      : vtkWebGPUPolyDataMapper::GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE;
  }
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->LightingOff();
  renderer->AddActor(actor);
  auto* camera = renderer->GetActiveCamera();
  camera->SetPosition(0, 0, 5);
  camera->SetFocalPoint(0, 0, 0);
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1);
  camera->SetClippingRange(1, 10);

  // Coincident topology resolution is off at first, so the triangles use the
  // rasterized depth until a step changes this.
  bool writesDepth = false;
  // The shaders are generated again exactly when the pipelines are rebuilt, and all
  // of them either write the fragment depth or leave it to the rasterizer.
  const auto checkShaders = [&](bool rebuild)
  {
    const auto depthWrites = mapper->TakeDepthWrites();
    if (depthWrites.empty() == rebuild ||
      std::count(depthWrites.begin(), depthWrites.end(), writesDepth) !=
        static_cast<std::ptrdiff_t>(depthWrites.size()))
    {
      std::cerr << "Expected " << (rebuild ? "new" : "no new") << " triangle shaders"
                << (writesDepth ? " that write" : " that do not write")
                << " the fragment depth, got " << depthWrites.size() << " (bundles=" << bundles
                << ", triangulate=" << triangulate
                << ", otherVariantWritesDepth=" << otherVariantWritesDepth << ").\n";
      return false;
    }
    return true;
  };
  const auto renderDepth = [&](bool rebuild, float& depth)
  {
    window->Render();
    if (bundles && renderer->GetRebuildRenderBundle() != rebuild)
    {
      std::cerr << "Unexpected bundle " << (rebuild ? "reuse" : "rebuild") << ".\n";
      return false;
    }
    if (!checkShaders(rebuild))
    {
      return false;
    }
    if (!window->GetZbufferData(64, 64, 64, 64, &depth) || !(depth > 0 && depth < 1))
    {
      std::cerr << "Could not read the plane's depth.\n";
      return false;
    }
    return true;
  };
  const auto checkDepth = [&](bool rebuild, double expected)
  {
    float depth = 1;
    if (!renderDepth(rebuild, depth))
    {
      return false;
    }
    if (std::abs(depth - expected) > 1e-5)
    {
      std::cerr << "Expected depth " << expected << ", got " << depth << " (bundles=" << bundles
                << ", triangulate=" << triangulate
                << ", otherVariantWritesDepth=" << otherVariantWritesDepth << ").\n";
      return false;
    }
    return true;
  };

  float baseline = 1;
  if (!renderDepth(true, baseline) || !checkDepth(false, baseline))
  {
    return false;
  }

  // The mode change enables the depth-export pipeline even with zero offsets.
  // Subsequent parameter changes update uniforms without rebuilding that pipeline.
  vtkMapper::SetResolveCoincidentTopologyToPolygonOffset();
  writesDepth = true;
  if (!checkDepth(true, baseline))
  {
    return false;
  }
  constexpr double offset = 8192.0 / 16777216.0;
  vtkMapper::SetResolveCoincidentTopologyPolygonOffsetParameters(0, 8192);
  if (!checkDepth(false, baseline + offset))
  {
    return false;
  }
  vtkMapper::SetResolveCoincidentTopologyPolygonOffsetParameters(0, 16384);
  if (!checkDepth(false, baseline + 2 * offset))
  {
    return false;
  }

  vtkMapper::SetResolveCoincidentTopologyToOff();
  writesDepth = false;
  if (!checkDepth(true, baseline) || !checkDepth(false, baseline))
  {
    return false;
  }

  // Shift-zbuffer mode also needs fragment depth, and must refresh existing actors.
  vtkMapper::SetResolveCoincidentTopologyZShift(2048);
  vtkMapper::SetResolveCoincidentTopologyToShiftZBuffer();
  writesDepth = true;
  if (!checkDepth(true, baseline + offset))
  {
    return false;
  }
  vtkMapper::SetResolveCoincidentTopologyToOff();
  writesDepth = false;
  if (!checkDepth(true, baseline))
  {
    return false;
  }

  // A point selection draws the triangles twice: with the ordinary shader, and with one
  // that writes a biased depth for the pass that hides the occluded points.
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  selector->SetArea(0, 0, 127, 127);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  const auto selectionDepthWrites = mapper->TakeDepthWrites();
  if (!selection ||
    std::count(selectionDepthWrites.begin(), selectionDepthWrites.end(), true) == 0 ||
    std::count(selectionDepthWrites.begin(), selectionDepthWrites.end(), false) == 0)
  {
    std::cerr << "Expected a point selection to build triangle shaders with and without the"
                 " fragment depth (bundles="
              << bundles << ", triangulate=" << triangulate << ").\n";
    return false;
  }
  if (!checkDepth(true, baseline))
  {
    return false;
  }

  // Translucent triangles drawn into the deep framebuffer store their depth in its nodes.
  renderer->UseDeepFramebufferTransparencyOn();
  actor->GetProperty()->SetOpacity(0.5);
  window->Render();
  writesDepth = true;
  if (!checkShaders(true))
  {
    return false;
  }
  actor->GetProperty()->SetOpacity(1.0);
  writesDepth = false;
  if (!checkDepth(true, baseline))
  {
    return false;
  }
  (triangulate ? sawHomogeneousTriangles : sawMixedTriangles) |=
    triangulate ? mapper->SawHomogeneousTriangles : mapper->SawMixedTriangles;
  return true;
}
}

int TestConditionalFragmentDepth(int, char*[])
{
  RestoreCoincidentTopology restore;
  bool sawHomogeneousTriangles = false;
  bool sawMixedTriangles = false;
  for (bool bundles : { false, true })
  {
    for (bool triangulate : { false, true })
    {
      for (bool otherVariantWritesDepth : { false, true })
      {
        if (!Check(bundles, triangulate, otherVariantWritesDepth, sawHomogeneousTriangles,
              sawMixedTriangles))
        {
          return EXIT_FAILURE;
        }
      }
    }
  }
  if (!sawHomogeneousTriangles || !sawMixedTriangles)
  {
    std::cerr << "The test did not build both triangle pipeline variants.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
