// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "Private/vtkWebGPUBoundaryEdges.h"
#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataSetSurfaceFilter.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPartitionedDataSet.h"
#include "vtkPlane.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRecoverGeometryWireframe.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkTesting.h"
#include "vtkUnstructuredGrid.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUPolyDataMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWindowToImageFilter.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <string>

namespace
{
class vtkBoundaryBudgetMapper : public vtkWebGPUPolyDataMapper
{
public:
  static vtkBoundaryBudgetMapper* New();
  vtkTypeMacro(vtkBoundaryBudgetMapper, vtkWebGPUPolyDataMapper);
  void LimitBoundaryBuffers(std::uint64_t bytes)
  {
    if (this->BoundaryEdges)
    {
      this->BoundaryEdges->SetMaximumBufferSize(bytes);
    }
  }
  void LimitStorageBindings(std::uint32_t count)
  {
    if (this->BoundaryEdges)
    {
      this->BoundaryEdges->SetMaximumStorageBuffersPerShaderStage(count);
    }
  }
  // An image comparison cannot tell continuous coverage from its fallback
  // when the two differ by few pixels, so tests also check the active path.
  bool UsesContinuousBoundaries() const { return this->HasBoundaryEdges(); }
};
vtkStandardNewMacro(vtkBoundaryBudgetMapper);

bool CheckContinuousBoundaries(vtkBoundaryBudgetMapper* mapper, bool expected, const char* what)
{
  if (mapper->UsesContinuousBoundaries() == expected)
  {
    return true;
  }
  std::cerr << what << ": expected " << (expected ? "continuous" : "triangle-local")
            << " boundary edges.\n";
  return false;
}

vtkSmartPointer<vtkPolyData> MakeSurface(int resolution, bool curved)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> cells;
  vtkNew<vtkIdTypeArray> owners;
  owners->SetName("OriginalFaces");
  // A dense triangulation creates interior triangles touching the boundary at
  // only one vertex: testing only their own visible edges leaves triangular gaps.
  for (int y = 0; y <= resolution; ++y)
  {
    for (int x = 0; x <= resolution; ++x)
    {
      const double u = 2.0 * x / resolution - 1.0;
      const double v = 2.0 * y / resolution - 1.0;
      points->InsertNextPoint(u, v, curved ? 0.3 * (1 - u * u) * (1 - v * v) : 0.0);
    }
  }
  for (int y = 0; y < resolution; ++y)
  {
    for (int x = 0; x < resolution; ++x)
    {
      const vtkIdType a = y * (resolution + 1) + x;
      const vtkIdType b = a + 1;
      const vtkIdType c = b + resolution + 1;
      const vtkIdType d = a + resolution + 1;
      const vtkIdType first[] = { a, b, c };
      const vtkIdType second[] = { a, c, d };
      cells->InsertNextCell(3, first);
      cells->InsertNextCell(3, second);
      const vtkIdType owner = (2 * x / resolution) + 2 * (2 * y / resolution);
      owners->InsertNextValue(owner);
      owners->InsertNextValue(owner);
    }
  }
  vtkNew<vtkPolyData> mesh;
  mesh->SetPoints(points);
  mesh->SetPolys(cells);
  mesh->GetCellData()->AddArray(owners);
  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputData(mesh);
  recover->SetCellIdsAttribute(owners->GetName());
  recover->PreserveOriginalPointIdsOn();
  recover->Update();
  return recover->GetOutput();
}

vtkSmartPointer<vtkPolyData> MakeQuadraticSurface()
{
  vtkNew<vtkPoints> points;
  const double coordinates[][3] = { { -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 },
    { 0, -1.2, 0.2 }, { 1.2, 0, 0.2 }, { 0, 1.2, 0.2 }, { -1.2, 0, 0.2 }, { 0, 0, 0.5 } };
  for (const auto& p : coordinates)
  {
    points->InsertNextPoint(p);
  }
  vtkNew<vtkUnstructuredGrid> grid;
  grid->SetPoints(points);
  const vtkIdType ids[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
  grid->InsertNextCell(VTK_BIQUADRATIC_QUAD, 9, ids);
  vtkNew<vtkDataSetSurfaceFilter> surface;
  surface->SetInputData(grid);
  surface->PassThroughCellIdsOn();
  surface->SetOriginalCellIdsName("OriginalFaces");
  surface->SetNonlinearSubdivisionLevel(4);
  vtkNew<vtkRecoverGeometryWireframe> recover;
  recover->SetInputConnection(surface->GetOutputPort());
  recover->SetCellIdsAttribute("OriginalFaces");
  recover->PreserveOriginalPointIdsOn();
  recover->Update();
  return recover->GetOutput();
}

// Degenerate strips add cells without adding fragments.
vtkSmartPointer<vtkPolyData> MakeStrips(int count)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> strips;
  for (int i = 0; i < count; ++i)
  {
    const vtkIdType ids[] = { points->InsertNextPoint(0, 0, 0), points->InsertNextPoint(0, 0, 0),
      points->InsertNextPoint(0, 0, 0) };
    strips->InsertNextCell(3, ids);
  }
  vtkNew<vtkPolyData> mesh;
  mesh->SetPoints(points);
  mesh->SetStrips(strips);
  return mesh;
}

vtkSmartPointer<vtkImageData> Capture(vtkRenderWindow* window)
{
  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(window);
  capture->Update();
  return capture->GetOutput();
}

void SetEdges(vtkActor* actor, double width, double opacity)
{
  auto* property = actor->GetProperty();
  property->LightingOff();
  property->SetColor(0.55, 0.8, 0.85);
  property->EdgeVisibilityOn();
  property->SetEdgeColor(0.05, 0.1, 0.2);
  property->SetUseLineWidthForEdgeThickness(false);
  property->SetEdgeWidth(width);
  property->SetEdgeOpacity(opacity);
}
}

int TestSurfaceBoundaryEdges(int argc, char* argv[])
{
  bool folded = false;
  bool fallback = false;
  bool bindings = false;
  bool bindingRecovery = false;
  bool strips = false;
  for (int i = 1; i < argc; ++i)
  {
    folded |= std::string(argv[i]) == "--folded";
    fallback |= std::string(argv[i]) == "--fallback";
    bindings |= std::string(argv[i]) == "--bindings";
    bindingRecovery |= std::string(argv[i]) == "--binding-recovery";
    strips |= std::string(argv[i]) == "--strips";
  }
  vtkNew<vtkWebGPUConfiguration> configuration;
  if (!configuration->Initialize())
  {
    return EXIT_FAILURE;
  }
  WGPULimits limits = WGPU_LIMITS_INIT;
  if (wgpuDeviceGetLimits(configuration->GetDevice(), &limits) != WGPUStatus_Success)
  {
    return EXIT_FAILURE;
  }
  // Fallback images remain valid on minimum-limit devices. Continuous-coverage
  // images require the reserved layouts, including room for later IBL changes.
  const std::uint32_t requiredBindings = (folded || bindingRecovery) ? 7u : 9u;
  if (!fallback && !bindings && !strips &&
    limits.maxStorageBuffersPerShaderStage < requiredBindings)
  {
    std::cout << "Continuous boundary image requires " << requiredBindings
              << " storage buffers per shader stage; use the fallback tests on this device.\n";
    return VTK_SKIP_RETURN_CODE;
  }
  if (strips)
  {
    // The composite mapper numbers every cell of a block, triangle strips
    // included. Strip cells in an earlier block must not shift the patches of a
    // later block.
    vtkNew<vtkRenderWindow> window;
    vtkWebGPURenderWindow::SafeDownCast(window)->SetWGPUConfiguration(configuration);
    window->SetSize(400, 400);
    window->SetMultiSamples(0);
    auto stripBlock = MakeStrips(37);
    vtkNew<vtkPartitionedDataSet> partitions;
    partitions->SetPartition(0, stripBlock);
    partitions->SetPartition(1, MakeSurface(32, false));
    vtkNew<vtkCompositePolyDataMapper> mapper;
    mapper->SetInputDataObject(partitions);
    mapper->ScalarVisibilityOff();
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    SetEdges(actor, 8, 1);
    vtkNew<vtkWebGPURenderer> renderer;
    renderer->SetBackground(0.95, 0.96, 0.98);
    renderer->AddActor(actor);
    renderer->GetActiveCamera()->ParallelProjectionOn();
    window->AddRenderer(renderer);
    renderer->ResetCamera();
    window->Render();
    auto withStrips = Capture(window);
    vtkNew<vtkCellArray> noStrips;
    stripBlock->SetStrips(noStrips);
    partitions->Modified();
    window->Render();
    auto withoutStrips = Capture(window);
    auto* a = static_cast<unsigned char*>(withStrips->GetScalarPointer());
    auto* b = static_cast<unsigned char*>(withoutStrips->GetScalarPointer());
    const vtkIdType size =
      withStrips->GetNumberOfPoints() * withStrips->GetNumberOfScalarComponents();
    if (withoutStrips->GetNumberOfPoints() != withStrips->GetNumberOfPoints() ||
      !std::equal(a, a + size, b))
    {
      std::cerr << "Strip cells in an earlier block changed the boundary edges.\n";
      return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
  }
  if (fallback || bindings)
  {
    vtkNew<vtkRenderWindow> window;
    vtkWebGPURenderWindow::SafeDownCast(window)->SetWGPUConfiguration(configuration);
    window->SetSize(800, 400);
    window->SetMultiSamples(0);
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->SetRenderWindow(window);
    std::array<vtkSmartPointer<vtkBoundaryBudgetMapper>, 2> mappers;
    for (int i = 0; i < 2; ++i)
    {
      mappers[i] = vtkSmartPointer<vtkBoundaryBudgetMapper>::New();
      // Left: change from continuous coverage to a resource-limit fallback.
      // Right: a patch exceeds the bounded dense-tile search from the first frame.
      mappers[i]->SetInputData(MakeSurface(i == 0 ? 32 : 256, false));
      mappers[i]->ScalarVisibilityOff();
      vtkNew<vtkActor> actor;
      actor->SetMapper(mappers[i]);
      SetEdges(actor, 16, 1);
      actor->RotateZ(17);
      vtkNew<vtkWebGPURenderer> renderer;
      renderer->SetViewport(0.5 * i, 0, 0.5 * (i + 1), 1);
      renderer->SetBackground(0.95, 0.96, 0.98);
      renderer->SetUseRenderBundles(i == 0);
      renderer->AddActor(actor);
      renderer->GetActiveCamera()->ParallelProjectionOn();
      window->AddRenderer(renderer);
      renderer->ResetCamera();
      renderer->GetActiveCamera()->Zoom(1.2);
    }
    window->Render();
    // The right surface exceeds the per-patch search limit from the first frame.
    bool pathsValid = CheckContinuousBoundaries(mappers[0], true, "Before the limit") &&
      CheckContinuousBoundaries(mappers[1], false, "Dense patches");
    if (bindings)
    {
      // Adding a plane exhausts the binding budget without clipping the image.
      mappers[0]->LimitStorageBindings(7);
      vtkNew<vtkPlane> plane;
      plane->SetOrigin(-2, 0, 0);
      plane->SetNormal(1, 0, 0);
      mappers[0]->AddClippingPlane(plane);
    }
    else
    {
      // Keep ordinary geometry buffers available while rejecting boundary buffers.
      mappers[0]->LimitBoundaryBuffers(1024);
    }
    window->Render();
    if (bindings)
    {
      // Cache the clipped layout before removing it on a later frame.
      window->Render();
      // Stay in fallback while removing the plane: the smaller layout still
      // cannot fit this budget, but must stop referencing the old plane buffer.
      mappers[0]->LimitStorageBindings(6);
      mappers[0]->RemoveAllClippingPlanes();
      window->Render();
    }
    window->Render();
    pathsValid &= CheckContinuousBoundaries(mappers[0], false, "After the limit");
    const int result = vtkRegressionTestImageThreshold(window, 0.005);
    if (result == vtkRegressionTester::DO_INTERACTOR)
    {
      interactor->Start();
    }
    return !result || !pathsValid;
  }
  if (folded || bindingRecovery)
  {
    vtkNew<vtkRenderWindow> window;
    vtkWebGPURenderWindow::SafeDownCast(window)->SetWGPUConfiguration(configuration);
    window->SetSize(800, 400);
    window->SetMultiSamples(0);
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->SetRenderWindow(window);
    vtkNew<vtkBoundaryBudgetMapper> mapper;
    mapper->SetInputData(MakeQuadraticSurface());
    mapper->ScalarVisibilityOff();
    for (int i = 0; i < 2; ++i)
    {
      vtkNew<vtkActor> actor;
      actor->SetMapper(mapper);
      SetEdges(actor, 16, 1);
      actor->RotateX(i == 0 ? 80 : -80);
      // Preserve the far boundary on its own translucent sheet; do not paint
      // it onto the front sheet or discard it as if the surface were opaque.
      actor->GetProperty()->SetOpacity(i == 0 ? 1 : 0.5);
      vtkNew<vtkWebGPURenderer> renderer;
      renderer->SetViewport(0.5 * i, 0, 0.5 * (i + 1), 1);
      renderer->SetBackground(0.95, 0.96, 0.98);
      renderer->SetUseRenderBundles(i == 0);
      renderer->AddActor(actor);
      renderer->GetActiveCamera()->ParallelProjectionOn();
      window->AddRenderer(renderer);
      renderer->ResetCamera();
      renderer->GetActiveCamera()->Zoom(1.3);
    }
    window->Render();
    bool pathsValid = true;
    if (bindingRecovery)
    {
      mapper->LimitStorageBindings(7);
      vtkNew<vtkPlane> plane;
      plane->SetOrigin(-2, 0, 0);
      plane->SetNormal(1, 0, 0);
      mapper->AddClippingPlane(plane);
      window->Render();
      pathsValid = CheckContinuousBoundaries(mapper, false, "Clipped layout");
      // Both shared views must regain continuous coverage when the layout fits.
      mapper->RemoveAllClippingPlanes();
      window->Render();
    }
    window->Render();
    pathsValid &= CheckContinuousBoundaries(mapper, true, "Final layout");
    const int result = vtkRegressionTestImageThreshold(window, 0.005);
    if (result == vtkRegressionTester::DO_INTERACTOR)
    {
      interactor->Start();
    }
    return !result || !pathsValid;
  }
  vtkNew<vtkRenderWindow> window;
  vtkWebGPURenderWindow::SafeDownCast(window)->SetWGPUConfiguration(configuration);
  window->SetSize(600, 600);
  window->SetMultiSamples(0);
  vtkNew<vtkRenderWindowInteractor> interactor;
  interactor->SetRenderWindow(window);
  std::array<vtkSmartPointer<vtkWebGPURenderer>, 4> renderers;
  for (int i = 0; i < 4; ++i)
  {
    renderers[i] = vtkSmartPointer<vtkWebGPURenderer>::New();
    auto* renderer = renderers[i].GetPointer();
    renderer->SetViewport(0.5 * (i % 2), 0.5 * (i / 2), 0.5 * (i % 2 + 1), 0.5 * (i / 2 + 1));
    renderer->SetBackground(0.95, 0.96, 0.98);
    renderer->SetUseRenderBundles(i % 2 == 0);
    window->AddRenderer(renderer);
    renderer->GetActiveCamera()->ParallelProjectionOn();
  }

  vtkNew<vtkBoundaryBudgetMapper> sharedMapper;
  sharedMapper->SetInputData(MakeSurface(64, false));
  sharedMapper->ScalarVisibilityOff();
  vtkNew<vtkActor> flat;
  flat->SetMapper(sharedMapper);
  SetEdges(flat, 8, 0.5);
  flat->RotateZ(17);
  renderers[0]->AddActor(flat);

  // Two actors share geometry, but use different transforms and widths.
  vtkNew<vtkActor> shared;
  shared->SetMapper(sharedMapper);
  SetEdges(shared, 3, 1);
  shared->SetScale(0.45);
  shared->SetPosition(0.8, 0.65, 0.1);
  shared->RotateZ(-23);
  renderers[0]->AddActor(shared);

  // A separate viewport shares the same mapper and uses perspective projection.
  vtkNew<vtkActor> perspective;
  perspective->SetMapper(sharedMapper);
  SetEdges(perspective, 5, 0.75);
  perspective->RotateX(52);
  renderers[1]->AddActor(perspective);
  renderers[1]->GetActiveCamera()->ParallelProjectionOff();

  // Real higher-order tessellation, including interior triangles with mask zero.
  vtkNew<vtkBoundaryBudgetMapper> quadraticMapper;
  quadraticMapper->SetInputData(MakeQuadraticSurface());
  quadraticMapper->ScalarVisibilityOff();
  vtkNew<vtkActor> quadratic;
  quadratic->SetMapper(quadraticMapper);
  SetEdges(quadratic, 12, 0.6);
  quadratic->RotateX(25);
  renderers[2]->AddActor(quadratic);

  // Composite ownership and clipping. Dense boundary segments force tile overflow.
  vtkNew<vtkPartitionedDataSet> partitions;
  partitions->SetPartition(0, MakeSurface(128, true));
  partitions->SetPartition(1, MakeQuadraticSurface());
  vtkNew<vtkCompositePolyDataMapper> compositeMapper;
  compositeMapper->SetInputDataObject(partitions);
  compositeMapper->ScalarVisibilityOff();
  vtkNew<vtkPlane> plane;
  plane->SetOrigin(-0.7, 0, 0);
  plane->SetNormal(1, 0.4, 0);
  compositeMapper->AddClippingPlane(plane);
  vtkNew<vtkActor> composite;
  composite->SetMapper(compositeMapper);
  SetEdges(composite, 7, 0.65);
  renderers[3]->AddActor(composite);

  for (auto& renderer : renderers)
  {
    renderer->ResetCamera();
    renderer->GetActiveCamera()->Zoom(1.1);
  }
  window->Render();
  // Exercise cache invalidation and bundle reuse before capturing the final frame.
  flat->RotateZ(8);
  shared->SetPosition(0.6, 0.65, 0.1);
  quadratic->GetProperty()->SetEdgeOpacity(0);
  renderers[1]->GetActiveCamera()->Azimuth(12);
  window->Render();
  quadratic->GetProperty()->SetEdgeOpacity(0.6);
  renderers[2]->GetActiveCamera()->Zoom(1.12);
  window->SetSize(620, 580);
  window->Render();
  // Change only view state after resizing has finished allocating GPU resources.
  flat->RotateZ(4);
  renderers[1]->GetActiveCamera()->Azimuth(6);
  window->Render();

  // Missing wedges cover relatively few pixels; the default 0.05 threshold
  // accepts the old, visibly discontinuous result (error 0.0326).
  const bool pathsValid = CheckContinuousBoundaries(sharedMapper, true, "Shared mapper") &&
    CheckContinuousBoundaries(quadraticMapper, true, "Quadratic mapper");
  const int result = vtkRegressionTestImageThreshold(window, 0.01);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    interactor->Start();
  }
  return !result || !pathsValid;
}
