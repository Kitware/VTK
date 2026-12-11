// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLIndexBufferObject.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkOpenGLPointGaussianMapperHelper.h"
#include "vtkOpenGLVertexBufferObject.h"
#include "vtkOpenGLVertexBufferObjectGroup.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkShader.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numeric>
#include <vector>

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

class SortingHelper : public vtkOpenGLPointGaussianMapperHelper
{
public:
  static SortingHelper* New();
  vtkTypeMacro(SortingHelper, vtkOpenGLPointGaussianMapperHelper);
  std::vector<unsigned int> GetOrder()
  {
    auto* buffer = this->Primitives[PrimitivePoints].IBO;
    std::vector<unsigned int> order(buffer->IndexCount);
    if (order.empty())
    {
      return order;
    }
    if (auto* instanceIds = this->VBOs->GetVBO("pointIdMC"))
    {
      // Instanced draws read the sorted point IDs as four little-endian bytes.
      std::vector<unsigned char> bytes(4 * order.size());
      instanceIds->Download(bytes.data(), bytes.size());
      for (size_t i = 0; i < order.size(); ++i)
      {
        order[i] = bytes[4 * i] | (bytes[4 * i + 1] << 8) | (bytes[4 * i + 2] << 16) |
          (static_cast<unsigned int>(bytes[4 * i + 3]) << 24);
      }
    }
    else
    {
      buffer->Download(order.data(), order.size());
    }
    return order;
  }
};
vtkStandardNewMacro(SortingHelper);

class SortingMapper : public vtkOpenGLPointGaussianMapper
{
public:
  static SortingMapper* New();
  vtkTypeMacro(SortingMapper, vtkOpenGLPointGaussianMapper);
  std::vector<unsigned int> GetOrder()
  {
    return this->Helpers.empty() ? std::vector<unsigned int>{}
                                 : static_cast<SortingHelper*>(this->Helpers[0])->GetOrder();
  }

protected:
  vtkOpenGLPointGaussianMapperHelper* CreateHelper() override
  {
    auto* helper = SortingHelper::New();
    helper->Owner = this;
    return helper;
  }
};
vtkStandardNewMacro(SortingMapper);

/**
 * Check default rendering options, independent instancing/depth-sorting flags,
 * and preservation of both options by ShallowCopy.
 */
int TestRenderingModes()
{
  vtkNew<SortingMapper> mapper;
  CHECK(!mapper->GetUseInstancing());
  CHECK(!mapper->GetUseDepthSorting());
  mapper->UseInstancingOn();
  mapper->UseDepthSortingOn();
  CHECK(mapper->GetUseInstancing());
  CHECK(mapper->GetUseDepthSorting());
  mapper->UseInstancingOff();
  CHECK(mapper->GetUseDepthSorting());
  mapper->UseDepthSortingOn();
  mapper->SetScaleFactor(0.005);
  mapper->EmissiveOff();
  vtkNew<vtkOpenGLPointGaussianMapper> copy;
  copy->ShallowCopy(mapper);
  CHECK(copy->GetUseDepthSorting());
  CHECK(!copy->GetUseInstancing());
  mapper->UseInstancingOn();
  copy->ShallowCopy(mapper);
  CHECK(copy->GetUseDepthSorting());
  CHECK(copy->GetUseInstancing());
  mapper->UseInstancingOff();

  return EXIT_SUCCESS;
}

/**
 * Check back-to-front draw indices after camera, actor, and input changes,
 * including precise and deterministic depth ordering with the CPU fallback.
 */
int TestDepthOrder()
{
  vtkNew<SortingMapper> mapper;
  mapper->UseDepthSortingOn();
  mapper->SetScaleFactor(0.005);
  mapper->EmissiveOff();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->ForceTranslucentOn();
  actor->GetProperty()->LightingOff();
  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> window;
  window->AddRenderer(renderer);
  window->SetSize(64, 64);
  window->SetMultiSamples(0);
  vtkCamera* camera = renderer->GetActiveCamera();
  // A second window showing the same actor and camera. Switching windows
  // releases the helper's resources without modifying the mapper, so the same
  // helper must recreate them, including the GPU sort's depth buffer.
  vtkNew<vtkRenderer> otherRenderer;
  otherRenderer->AddActor(actor);
  otherRenderer->SetActiveCamera(camera);
  vtkNew<vtkRenderWindow> otherWindow;
  otherWindow->AddRenderer(otherRenderer);
  otherWindow->SetSize(64, 64);
  otherWindow->SetMultiSamples(0);

  // Iterate over point counts covering empty and single-point inputs, a small
  // non-power-of-two input, and a larger input spanning multiple GPU workgroups.
  // The non-power-of-two counts also exercise padding for GPU bitonic sorting.
  for (const int count : { 0, 1, 5, 1031 })
  {
    vtkNew<vtkPoints> points;
    for (int i = 0; i < count; ++i)
    {
      points->InsertNextPoint(
        (i % 7) * 0.01, (i % 11) * 0.01, 2.0 * ((i * 977) % count) / count - 1.0);
    }
    vtkNew<vtkPolyData> data;
    data->SetPoints(points);
    mapper->SetInputData(data);
    std::vector<unsigned int> expected(count);
    std::iota(expected.begin(), expected.end(), 0);
    // Check the initial order, a small camera rotation, the reversed view,
    // actor rotation, and modified points with a vertex subset. These changes
    // must update sorting rather than reuse an outdated draw order.
    for (int change = 0; change < 5; ++change)
    {
      camera->SetPosition(change == 1 ? 0.01 : 0.0, 0.0, change == 2 ? -4.0 : 4.0);
      camera->SetFocalPoint(0, 0, 0);
      actor->SetOrientation(0, change == 3 ? 75 : 0, 0);
      actor->SetScale(1.3, 0.7, 0.9);
      if (change == 4 && count > 1)
      {
        double point[3];
        points->GetPoint(0, point);
        point[2] = 0.75;
        points->SetPoint(0, point);
        points->Modified();
        vtkNew<vtkCellArray> vertices;
        expected.clear();
        for (vtkIdType i = count - 1; i >= 0; i -= 2)
        {
          vertices->InsertNextCell(1, &i);
          expected.push_back(static_cast<unsigned int>(i));
        }
        data->SetVerts(vertices);
      }
      renderer->ResetCameraClippingRange();
      window->Render();
      if (count == 0 && change == 0)
      {
        std::cout << "Compute shaders available: " << vtkShader::IsComputeShaderSupported() << '\n';
      }
      auto order = mapper->GetOrder();
      auto ids = order;
      auto sortedExpected = expected;
      std::sort(ids.begin(), ids.end());
      std::sort(sortedExpected.begin(), sortedExpected.end());
      // Sorting must preserve exactly the expected point IDs, without missing,
      // extra, or duplicated entries. The following loop checks their depth order.
      CHECK(ids == sortedExpected);
      double lastDepth = -1.e100;
      for (const auto id : order)
      {
        double model[4] = { 0, 0, 0, 1 };
        double world[4];
        points->GetPoint(id, model);
        actor->GetMatrix()->MultiplyPoint(model, world);
        const double* view = camera->GetDirectionOfProjection();
        const double depth = -(view[0] * world[0] + view[1] * world[1] + view[2] * world[2]);
        CHECK(depth + 1.e-6 >= lastDepth);
        lastDepth = depth;
      }
      // Recreate the buffers and compute programs without rebuilding the helper.
      mapper->ReleaseGraphicsResources(window);
      window->Render();
      CHECK(mapper->GetOrder() == order);
      // Render the same actor in the other window, then back in this one.
      otherWindow->Render();
      CHECK(mapper->GetOrder() == order);
      window->Render();
      CHECK(mapper->GetOrder() == order);
    }
  }
  {
    // Nonfinite depths must not push real splats out of the drawn range, and
    // the finite splats must stay in depth order.
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double depths[] = { 0.5, nan, -0.5, inf, 0.25, -inf, -0.25 };
    vtkNew<vtkPoints> points;
    for (double z : depths)
    {
      points->InsertNextPoint(0, 0, z);
    }
    vtkNew<vtkPolyData> data;
    data->SetPoints(points);
    mapper->SetInputData(data);
    actor->SetOrientation(0, 0, 0);
    actor->SetScale(1, 1, 1);
    std::vector<unsigned int> expected(points->GetNumberOfPoints());
    std::iota(expected.begin(), expected.end(), 0);
    // View from +z, from -z, then from +z again. The GPU sort starts from the
    // previous sorted indices, so the last view checks that resorting an
    // already sorted buffer still gives a correct order.
    for (int sign : { 1, -1, 1 })
    {
      camera->SetPosition(0, 0, 4 * sign);
      // Set by hand, since the bounds used to reset it contain inf and NaN.
      camera->SetClippingRange(0.1, 10);
      window->Render();
      // GetOrder returns the drawn indices only, without the padding.
      auto order = mapper->GetOrder();
      // Every point is drawn exactly once. Padding that sorted into the drawn
      // range would show up as a repeated index 0 and a missing point.
      auto ids = order;
      std::sort(ids.begin(), ids.end());
      CHECK(ids == expected);
      // Depth along the view direction is sign * z, larger meaning nearer.
      // Splats must be drawn back to front, so these depths must be ascending.
      // NaN and +/-inf have no meaningful depth and are left out.
      std::vector<double> finite;
      for (const auto id : order)
      {
        if (std::isfinite(depths[id]))
        {
          finite.push_back(sign * depths[id]);
        }
      }
      CHECK(std::is_sorted(finite.begin(), finite.end()));
    }
  }
  // Instancing always sorts on the CPU; the geometry-shader path does so only
  // without compute shaders.
  for (const bool instancing : { false, true })
  {
    if (!instancing && vtkShader::IsComputeShaderSupported())
    {
      continue;
    }
    mapper->SetUseInstancing(instancing);
    // CPU radix sorting must retain double precision, treat signed zeros as
    // equal, and break equal-depth ties by original point ID even when the
    // input Verts list is reversed. Compare both camera directions directly.
    vtkNew<vtkPoints> points;
    points->SetDataTypeToDouble();
    const double depths[] = { 0.0, -0.0, 1.0 + 1.e-12, 1.0, -1.0 - 1.e-12, -1.0, 1.0, -1.0 };
    vtkNew<vtkCellArray> vertices;
    for (double z : depths)
    {
      points->InsertNextPoint(0, 0, z);
    }
    for (vtkIdType id = points->GetNumberOfPoints() - 1; id >= 0; --id)
    {
      vertices->InsertNextCell(1, &id);
    }
    vtkNew<vtkPolyData> data;
    data->SetPoints(points);
    data->SetVerts(vertices);
    mapper->SetInputData(data);
    actor->SetOrientation(0, 0, 0);
    actor->SetScale(1, 1, 1);
    for (int sign : { 1, -1 })
    {
      camera->SetPosition(0, 0, 4 * sign);
      renderer->ResetCameraClippingRange();
      window->Render();
      std::vector<unsigned int> expected(points->GetNumberOfPoints());
      std::iota(expected.begin(), expected.end(), 0);
      std::sort(expected.begin(), expected.end(),
        [&](unsigned int a, unsigned int b)
        {
          const double da = sign * depths[a], db = sign * depths[b];
          return da < db || (da == db && a < b);
        });
      CHECK(mapper->GetOrder() == expected);
    }
  }
  mapper->UseInstancingOff();
  return EXIT_SUCCESS;
}
}

int TestPointGaussianMapperDepthSorting(int, char*[])
{
  CHECK(TestRenderingModes() == EXIT_SUCCESS);
  CHECK(TestDepthOrder() == EXIT_SUCCESS);
  return EXIT_SUCCESS;
}
