// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// An edge takes its flag from the point it starts at. Before triangulating a polygon, the
// mappers drop the vertices that coincide with the one before them. The edge that follows a
// run of such vertices starts at the last of them, so it must take that vertex's flag. This
// test draws hexagons with repeated vertices and compares them with the same hexagons without
// the repeated vertices, whose edges carry the flags that must show. WebGPU draws these
// boundaries continuously when it can; TestTriangleEdgeFlagsCoincidentPoints covers its
// per-triangle edges.

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataSetAttributes.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

namespace
{
struct Corner
{
  int Vertex; // which of the six hexagon vertices
  unsigned char Flag;
};

// Hexagons side by side. Each lists its corners in order; a corner can repeat a vertex.
vtkSmartPointer<vtkPolyData> MakeHexagons(
  const std::vector<std::vector<Corner>>& hexagons, bool flags = true)
{
  vtkNew<vtkPoints> points;
  vtkNew<vtkCellArray> polygons;
  vtkNew<vtkUnsignedCharArray> edgeFlags;
  edgeFlags->SetName("EdgeFlags");
  for (std::size_t h = 0; h < hexagons.size(); ++h)
  {
    std::vector<vtkIdType> ids;
    for (const auto& corner : hexagons[h])
    {
      const double angle = vtkMath::Pi() / 3 * corner.Vertex;
      ids.push_back(points->InsertNextPoint(2.5 * h + std::cos(angle), std::sin(angle), 0));
      edgeFlags->InsertNextValue(corner.Flag);
    }
    polygons->InsertNextCell(static_cast<vtkIdType>(ids.size()), ids.data());
  }
  auto mesh = vtkSmartPointer<vtkPolyData>::New();
  mesh->SetPoints(points);
  mesh->SetPolys(polygons);
  if (flags)
  {
    mesh->GetPointData()->AddArray(edgeFlags);
    mesh->GetPointData()->SetActiveAttribute("EdgeFlags", vtkDataSetAttributes::EDGEFLAG);
  }
  return mesh;
}

vtkSmartPointer<vtkActor> MakeActor(vtkPolyData* mesh, bool composite)
{
  auto actor = vtkSmartPointer<vtkActor>::New();
  if (composite)
  {
    // A first block offsets the points of `mesh` in the batch. It lies behind `mesh`, which
    // hides it, so that the order in which the blocks are drawn does not matter.
    auto offset = MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 } } });
    for (vtkIdType i = 0; i < offset->GetNumberOfPoints(); ++i)
    {
      double point[3];
      offset->GetPoint(i, point);
      offset->GetPoints()->SetPoint(i, 0.5 * point[0], 0.5 * point[1], -0.5);
    }
    vtkNew<vtkPartitionedDataSetCollection> blocks;
    blocks->SetPartition(0, 0, offset);
    blocks->SetPartition(1, 0, mesh);
    vtkNew<vtkCompositePolyDataMapper> mapper;
    mapper->SetInputDataObject(blocks);
    actor->SetMapper(mapper);
  }
  else
  {
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputData(mesh);
    actor->SetMapper(mapper);
  }
  auto* property = actor->GetProperty();
  property->SetColor(0.3, 0.3, 0.8);
  property->SetEdgeColor(1, 1, 0);
  property->SetLineWidth(4);
  property->EdgeVisibilityOn();
  property->LightingOff();
  return actor;
}

vtkSmartPointer<vtkImageData> Show(vtkRenderWindow* renWin, vtkActor* actor)
{
  auto* renderer = renWin->GetRenderers()->GetFirstRenderer();
  if (!renderer->HasViewProp(actor))
  {
    renderer->RemoveAllViewProps();
    renderer->AddActor(actor);
    renderer->ResetCamera();
    renderer->GetActiveCamera()->Zoom(3.3);
  }
  renWin->Render();

  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(renWin);
  capture->Update();
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->DeepCopy(capture->GetOutput());
  return image;
}

vtkSmartPointer<vtkImageData> Capture(vtkRenderWindow* renWin, vtkPolyData* mesh, bool composite)
{
  return Show(renWin, MakeActor(mesh, composite));
}

vtkIdType CountDifferentPixels(vtkImageData* a, vtkImageData* b)
{
  auto* x = vtkUnsignedCharArray::SafeDownCast(a->GetPointData()->GetScalars());
  auto* y = vtkUnsignedCharArray::SafeDownCast(b->GetPointData()->GetScalars());
  const int components = x->GetNumberOfComponents();
  vtkIdType count = 0;
  for (vtkIdType i = 0; i < x->GetNumberOfTuples(); ++i)
  {
    count +=
      std::memcmp(x->GetPointer(components * i), y->GetPointer(components * i), components) != 0;
  }
  return count;
}
}

int TestEdgeFlagsCoincidentPoints(int, char*[])
{
  // 1. The edge after a repeated vertex is visible although the first copy hides its edge.
  // 2. The edge after a repeated vertex is hidden although the first copy shows its edge.
  // 3. The closing edge follows a repeated vertex, then a copy of the first vertex.
  // 4. A pentagon without repeated vertices whose visible edge has a flag of 255.
  // Every hexagon also hides its edge from vertex 3 to vertex 4. A polygon whose edges are all
  // visible can be drawn differently from one with a hidden edge.
  const auto repeated = MakeHexagons({
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 2, 0 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 }, { 0, 0 } },
    { { 0, 0 }, { 1, 255 }, { 2, 0 }, { 3, 0 }, { 4, 0 } },
  });
  const auto expected = MakeHexagons({
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 0 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 1 } },
    { { 0, 0 }, { 1, 1 }, { 2, 0 }, { 3, 0 }, { 4, 0 } },
  });
  const auto unflagged = MakeHexagons(
    {
      { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
      { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
      { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } },
      { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } },
    },
    false);

  vtkNew<vtkRenderer> renderer;
  vtkNew<vtkRenderWindow> renWin;
  renWin->AddRenderer(renderer);
  renWin->SetSize(800, 200);
  renWin->SetMultiSamples(0);

  int status = EXIT_SUCCESS;
  for (const bool composite : { false, true })
  {
    const char* mapper = composite ? "composite" : "single";
    const auto actual = Capture(renWin, repeated, composite);
    const auto reference = Capture(renWin, expected, composite);
    const vtkIdType error = CountDifferentPixels(actual, reference);
    if (error != 0)
    {
      std::cerr << mapper << ": repeated vertices change the edges in " << error << " pixels\n";
      status = EXIT_FAILURE;
    }
    // The hidden edge of the second hexagon covers many pixels.
    if (CountDifferentPixels(reference, Capture(renWin, unflagged, composite)) < 50)
    {
      std::cerr << mapper << ": the edge flags do not show\n";
      status = EXIT_FAILURE;
    }

    // Moving the repeated last point onto the first one keeps the triangles, but the closing
    // edge then starts at the first copy of the last point, which hides it.
    const auto moving =
      MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 } } });
    const auto actor = MakeActor(moving, composite);
    const auto before = Show(renWin, actor);
    double first[3];
    moving->GetPoint(0, first);
    moving->GetPoints()->SetPoint(6, first);
    moving->GetPoints()->Modified();
    const auto moved = Show(renWin, actor);
    vtkNew<vtkPolyData> copy;
    copy->DeepCopy(moving);
    const vtkIdType movedError = CountDifferentPixels(moved, Capture(renWin, copy, composite));
    if (movedError != 0)
    {
      std::cerr << mapper << ": moving a point leaves the edges of a new mapper in " << movedError
                << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(before, moved) < 50)
    {
      std::cerr << mapper << ": moving a point does not hide the closing edge\n";
      status = EXIT_FAILURE;
    }

    // Replacing the points with an array made before the first render does the same.
    const auto replacing =
      MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 } } });
    vtkNew<vtkPoints> closed;
    closed->DeepCopy(replacing->GetPoints());
    closed->SetPoint(6, first);
    const auto replacingActor = MakeActor(replacing, composite);
    const auto open = Show(renWin, replacingActor);
    replacing->SetPoints(closed);
    const auto replaced = Show(renWin, replacingActor);
    vtkNew<vtkPolyData> replacedCopy;
    replacedCopy->DeepCopy(replacing);
    const vtkIdType replacedError =
      CountDifferentPixels(replaced, Capture(renWin, replacedCopy, composite));
    if (replacedError != 0)
    {
      std::cerr << mapper << ": replacing the points leaves the edges of a new mapper in "
                << replacedError << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(open, replaced) < 50)
    {
      std::cerr << mapper << ": replacing the points does not hide the closing edge\n";
      status = EXIT_FAILURE;
    }

    // Moving the point while the actor shows its wireframe changes the surface shown next.
    const auto wireframed =
      MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 } } });
    const auto wireframedActor = MakeActor(wireframed, composite);
    const auto surface = Show(renWin, wireframedActor);
    wireframedActor->GetProperty()->SetRepresentationToWireframe();
    Show(renWin, wireframedActor);
    wireframed->GetPoints()->SetPoint(6, first);
    wireframed->GetPoints()->Modified();
    wireframedActor->GetProperty()->SetRepresentationToSurface();
    const auto surfaceAgain = Show(renWin, wireframedActor);
    vtkNew<vtkPolyData> wireframedCopy;
    wireframedCopy->DeepCopy(wireframed);
    const vtkIdType wireframeError =
      CountDifferentPixels(surfaceAgain, Capture(renWin, wireframedCopy, composite));
    if (wireframeError != 0)
    {
      std::cerr << mapper << ": moving a point in wireframe leaves the edges of a new mapper in "
                << wireframeError << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(surface, surfaceAgain) < 50)
    {
      std::cerr << mapper << ": moving a point in wireframe does not hide the closing edge\n";
      status = EXIT_FAILURE;
    }

    // Flags activated while the actor shows its wireframe apply to the surface shown next.
    const auto activated =
      MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 1 }, { 5, 0 }, { 5, 1 } } });
    activated->GetPointData()->SetActiveAttribute(-1, vtkDataSetAttributes::EDGEFLAG);
    const auto activatedActor = MakeActor(activated, composite);
    const auto inactive = Show(renWin, activatedActor);
    activatedActor->GetProperty()->SetRepresentationToWireframe();
    activated->GetPointData()->SetActiveAttribute("EdgeFlags", vtkDataSetAttributes::EDGEFLAG);
    Show(renWin, activatedActor);
    activated->GetPoints()->SetPoint(6, first);
    activated->GetPoints()->Modified();
    activatedActor->GetProperty()->SetRepresentationToSurface();
    const auto active = Show(renWin, activatedActor);
    vtkNew<vtkPolyData> activatedCopy;
    activatedCopy->DeepCopy(activated);
    const vtkIdType activatedError =
      CountDifferentPixels(active, Capture(renWin, activatedCopy, composite));
    if (activatedError != 0)
    {
      std::cerr << mapper << ": flags activated in wireframe leave the edges of a new mapper in "
                << activatedError << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(inactive, active) < 50)
    {
      std::cerr << mapper << ": flags activated in wireframe do not show\n";
      status = EXIT_FAILURE;
    }

    // Without edge flags, a moved point shows too.
    const auto plain =
      MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } } }, false);
    const auto plainActor = MakeActor(plain, composite);
    const auto plainBefore = Show(renWin, plainActor);
    // The polygon stays convex, so its triangles stay valid, and its bounds keep the camera of a
    // new actor.
    plain->GetPoints()->SetPoint(1, 0.25, std::sin(vtkMath::Pi() / 3), 0);
    plain->GetPoints()->Modified();
    const auto plainAfter = Show(renWin, plainActor);
    vtkNew<vtkPolyData> plainCopy;
    plainCopy->DeepCopy(plain);
    const vtkIdType plainError =
      CountDifferentPixels(plainAfter, Capture(renWin, plainCopy, composite));
    if (plainError != 0)
    {
      std::cerr << mapper << ": moving a point without flags leaves a new mapper's image in "
                << plainError << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(plainBefore, plainAfter) < 50)
    {
      std::cerr << mapper << ": moving a point without flags does not show\n";
      status = EXIT_FAILURE;
    }

    // An unused point added to a block moves the points of the blocks after it in a batch. The
    // order of the blocks is not known, so each block gets one.
    if (composite)
    {
      const auto left =
        MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } } }, false);
      const auto right =
        MakeHexagons({ { { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 } } }, false);
      for (vtkIdType i = 0; i < right->GetNumberOfPoints(); ++i)
      {
        double point[3];
        right->GetPoint(i, point);
        right->GetPoints()->SetPoint(i, point[0] + 2.5, point[1], point[2]);
      }
      vtkNew<vtkPartitionedDataSetCollection> pair;
      pair->SetPartition(0, 0, left);
      pair->SetPartition(1, 0, right);
      vtkNew<vtkCompositePolyDataMapper> pairMapper;
      pairMapper->SetInputDataObject(pair);
      vtkNew<vtkActor> pairActor;
      pairActor->SetMapper(pairMapper);
      pairActor->GetProperty()->EdgeVisibilityOn();
      // The added points are unused and inside the bounds, so the image must not change.
      const auto pairBefore = Show(renWin, pairActor);
      for (vtkPolyData* block : { left.GetPointer(), right.GetPointer() })
      {
        block->GetPoints()->InsertNextPoint(0, 0, 0);
        block->GetPoints()->Modified();
        const vtkIdType grownError = CountDifferentPixels(pairBefore, Show(renWin, pairActor));
        if (grownError != 0)
        {
          std::cerr << mapper << ": an added point changes the image in " << grownError
                    << " pixels\n";
          status = EXIT_FAILURE;
        }
      }
    }

    // Selecting a flag array older than the points shows its edges.
    const auto switching = MakeHexagons({ { { 0, 0 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } } });
    vtkNew<vtkUnsignedCharArray> allEdges;
    allEdges->SetName("AllEdges");
    allEdges->SetNumberOfTuples(switching->GetNumberOfPoints());
    allEdges->Fill(1);
    switching->GetPointData()->AddArray(allEdges);
    switching->GetPoints()->Modified();
    const auto switchingActor = MakeActor(switching, composite);
    const auto firstArray = Show(renWin, switchingActor);
    switching->GetPointData()->SetActiveAttribute("AllEdges", vtkDataSetAttributes::EDGEFLAG);
    const auto secondArray = Show(renWin, switchingActor);
    vtkNew<vtkPolyData> switched;
    switched->DeepCopy(switching);
    const vtkIdType switchError =
      CountDifferentPixels(secondArray, Capture(renWin, switched, composite));
    if (switchError != 0)
    {
      std::cerr << mapper << ": selecting another flag array leaves the edges of a new mapper in "
                << switchError << " pixels\n";
      status = EXIT_FAILURE;
    }
    if (CountDifferentPixels(firstArray, secondArray) < 50)
    {
      std::cerr << mapper << ": selecting another flag array does not show the hidden edge\n";
      status = EXIT_FAILURE;
    }
  }
  renderer->RemoveAllViewProps();
  return status;
}
