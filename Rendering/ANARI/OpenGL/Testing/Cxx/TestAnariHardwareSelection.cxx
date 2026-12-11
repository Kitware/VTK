// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkAssemblyPath.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkLogger.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPlaneSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkSmartVolumeMapper.h"
#include "vtkTesting.h"
#include "vtkUnsignedIntArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"

#include "vtkAnariOpenGLTestUtilities.h"
#include "vtkAnariPass.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace
{
vtkSmartPointer<vtkPolyData> MakePlane(double x, double y, int resolution)
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(x, y, 0.0);
  plane->SetPoint1(x + 1.0, y, 0.0);
  plane->SetPoint2(x, y + 1.0, 0.0);
  plane->SetResolution(resolution, resolution);
  plane->Update();
  return plane->GetOutput();
}

// A vertex, a line and a triangle, so that the cells do not start at the
// first primitive of the surface that draws them.
vtkSmartPointer<vtkPolyData> MakeMixedCells(double x, double y)
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(x + 0.1, y + 0.9, 0.0);
  points->InsertNextPoint(x + 0.1, y + 0.6, 0.0);
  points->InsertNextPoint(x + 0.9, y + 0.6, 0.0);
  points->InsertNextPoint(x, y, 0.0);
  points->InsertNextPoint(x + 1.0, y, 0.0);
  points->InsertNextPoint(x + 0.5, y + 0.4, 0.0);

  vtkNew<vtkCellArray> verts;
  verts->InsertNextCell({ 0 });
  vtkNew<vtkCellArray> lines;
  lines->InsertNextCell({ 1, 2 });
  vtkNew<vtkCellArray> polys;
  polys->InsertNextCell({ 3, 4, 5 });

  auto data = vtkSmartPointer<vtkPolyData>::New();
  data->SetPoints(points);
  data->SetVerts(verts);
  data->SetLines(lines);
  data->SetPolys(polys);
  return data;
}

// The pixel at the center of each cell has to report the prop, the block and
// the cell, whose id counts from firstCellId.
int CheckCells(vtkHardwareSelector* selector, vtkRenderer* renderer, vtkProp* prop,
  vtkPolyData* data, unsigned int block, vtkIdType firstCellId = 0)
{
  int failures = 0;
  for (vtkIdType cellId = 0; cellId < data->GetNumberOfCells(); cellId++)
  {
    vtkIdType numPoints = 0;
    const vtkIdType* pointIds = nullptr;
    data->GetCellPoints(cellId, numPoints, pointIds);
    double center[3] = { 0.0, 0.0, 0.0 };
    for (vtkIdType i = 0; i < numPoints; i++)
    {
      double point[3];
      data->GetPoint(pointIds[i], point);
      for (int c = 0; c < 3; c++)
      {
        center[c] += point[c] / numPoints;
      }
    }

    renderer->SetWorldPoint(center[0], center[1], center[2], 1.0);
    renderer->WorldToDisplay();
    const double* display = renderer->GetDisplayPoint();
    const unsigned int position[2] = { static_cast<unsigned int>(display[0]),
      static_cast<unsigned int>(display[1]) };

    const auto info = selector->GetPixelInformation(position);
    const vtkIdType expectedId = firstCellId + cellId;
    if (!info.Valid || info.Prop != prop || info.CompositeID != block ||
      info.AttributeID != expectedId)
    {
      vtkLogF(ERROR,
        "Pixel (%u, %u): expected prop %p, block %u, cell %lld, got prop %p, block %u, cell %lld",
        position[0], position[1], static_cast<void*>(prop), block,
        static_cast<long long>(expectedId), static_cast<void*>(info.Prop), info.CompositeID,
        static_cast<long long>(info.AttributeID));
      failures++;
    }
  }
  return failures;
}

vtkIdType CountSelectedCells(vtkSelection* selection, vtkProp* prop)
{
  vtkIdType count = 0;
  for (unsigned int i = 0; i < selection->GetNumberOfNodes(); i++)
  {
    vtkSelectionNode* node = selection->GetNode(i);
    if (node->GetProperties()->Get(vtkSelectionNode::PROP()) == prop)
    {
      count += node->GetSelectionList()->GetNumberOfTuples();
    }
  }
  return count;
}
}

/**
 * Select props, blocks and cells with a vtkHardwareSelector while the renderer
 * draws through ANARI.
 */
int TestAnariHardwareSelection(int argc, char* argv[])
{
  bool useDebugDevice = false;
  for (int i = 0; i < argc; i++)
  {
    if (!strcmp(argv[i], "--trace"))
    {
      useDebugDevice = true;
    }
  }

  vtkNew<vtkRenderWindow> renWin;
  renWin->SetSize(400, 400);
  renWin->SetMultiSamples(0);
  vtkNew<vtkRenderer> renderer;
  renWin->AddRenderer(renderer);

  // Quads, which ANARI draws as two triangles each. Their ids and their block
  // come from arrays, and the ids do not fit in the 24 bits of one pass.
  const vtkIdType firstQuadId = 20000000;
  const unsigned int quadBlock = 7;
  auto quads = MakePlane(0.0, 1.2, 4);
  vtkNew<vtkIdTypeArray> quadIds;
  quadIds->SetName("OriginalCellIds");
  vtkNew<vtkUnsignedIntArray> quadBlocks;
  quadBlocks->SetName("CompositeIndex");
  for (vtkIdType i = 0; i < quads->GetNumberOfCells(); i++)
  {
    quadIds->InsertNextValue(firstQuadId + i);
    quadBlocks->InsertNextValue(quadBlock);
  }
  quads->GetCellData()->AddArray(quadIds);
  quads->GetCellData()->AddArray(quadBlocks);
  vtkNew<vtkPolyDataMapper> quadMapper;
  quadMapper->SetInputData(quads);
  quadMapper->SetCellIdArrayName("OriginalCellIds");
  quadMapper->SetCompositeIdArrayName("CompositeIndex");
  vtkNew<vtkActor> quadActor;
  quadActor->SetMapper(quadMapper);
  renderer->AddActor(quadActor);

  auto mixed = MakeMixedCells(1.2, 1.2);
  vtkNew<vtkPolyDataMapper> mixedMapper;
  mixedMapper->SetInputData(mixed);
  vtkNew<vtkActor> mixedActor;
  mixedActor->SetMapper(mixedMapper);
  mixedActor->GetProperty()->SetPointSize(40.0);
  mixedActor->GetProperty()->SetLineWidth(40.0);
  renderer->AddActor(mixedActor);

  auto block1 = MakePlane(0.0, 0.0, 2);
  auto block2 = MakePlane(1.2, 0.0, 3);
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetBlock(0, block1);
  blocks->SetBlock(1, block2);
  vtkNew<vtkCompositePolyDataMapper> blockMapper;
  blockMapper->SetInputDataObject(blocks);
  vtkNew<vtkActor> blockActor;
  blockActor->SetMapper(blockMapper);
  renderer->AddActor(blockActor);

  auto hidden = MakePlane(2.4, 0.0, 1);
  vtkNew<vtkPolyDataMapper> hiddenMapper;
  hiddenMapper->SetInputData(hidden);
  vtkNew<vtkActor> hiddenActor;
  hiddenActor->SetMapper(hiddenMapper);
  hiddenActor->PickableOff();
  renderer->AddActor(hiddenActor);

  vtkNew<vtkImageData> image;
  image->SetDimensions(8, 8, 8);
  image->SetOrigin(2.4, 1.2, -0.5);
  image->SetSpacing(1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  std::fill_n(static_cast<unsigned char*>(image->GetScalarPointer()), 8 * 8 * 8, 200);
  vtkNew<vtkSmartVolumeMapper> volumeMapper;
  volumeMapper->SetRequestedRenderModeToAnari();
  volumeMapper->SetInputData(image);
  vtkNew<vtkPiecewiseFunction> opacity;
  opacity->AddPoint(0.0, 1.0);
  opacity->AddPoint(255.0, 1.0);
  vtkNew<vtkVolumeProperty> volumeProperty;
  volumeProperty->SetScalarOpacity(opacity);
  vtkNew<vtkVolume> volume;
  volume->SetMapper(volumeMapper);
  volume->SetProperty(volumeProperty);
  renderer->AddViewProp(volume);

  vtkNew<vtkAnariPass> anariPass;
  vtkAnariOpenGLTestUtilities::SetParameterDefaults(
    anariPass, renderer, useDebugDevice, "TestAnariHardwareSelection");
  renderer->SetPass(anariPass);
  renderer->ResetCamera();
  renWin->Render();

  const auto& extensions = vtkAnariOpenGLTestUtilities::GetDeviceExtensions(anariPass);
  if (!extensions.ANARI_KHR_FRAME_CHANNEL_OBJECT_ID ||
    !extensions.ANARI_KHR_FRAME_CHANNEL_PRIMITIVE_ID)
  {
    vtkLogF(WARNING, "The ANARI device does not render object and primitive ids.");
    return VTK_SKIP_RETURN_CODE;
  }

  int failures = 0;

  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetArea(0, 0, 399, 399);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_CELLS);
  if (!selector->CaptureBuffers())
  {
    vtkLogF(ERROR, "The selector could not capture its buffers.");
    return EXIT_FAILURE;
  }
  failures += CheckCells(selector, renderer, quadActor, quads, quadBlock, firstQuadId);
  failures += CheckCells(selector, renderer, mixedActor, mixed, 1);
  failures += CheckCells(selector, renderer, blockActor, block1, 1);
  failures += CheckCells(selector, renderer, blockActor, block2, 2);

  renderer->SetWorldPoint(2.9, 0.5, 0.0, 1.0);
  renderer->WorldToDisplay();
  const unsigned int hiddenPosition[2] = { static_cast<unsigned int>(
                                             renderer->GetDisplayPoint()[0]),
    static_cast<unsigned int>(renderer->GetDisplayPoint()[1]) };
  if (selector->GetPixelInformation(hiddenPosition).Valid)
  {
    vtkLogF(ERROR, "A prop that is not pickable was selected.");
    failures++;
  }

  renderer->SetWorldPoint(2.9, 1.7, 0.0, 1.0);
  renderer->WorldToDisplay();
  const unsigned int volumePosition[2] = { static_cast<unsigned int>(
                                             renderer->GetDisplayPoint()[0]),
    static_cast<unsigned int>(renderer->GetDisplayPoint()[1]) };
  if (selector->GetPixelInformation(volumePosition).Prop != volume)
  {
    vtkLogF(ERROR, "The volume was not selected.");
    failures++;
  }

  vtkSmartPointer<vtkSelection> selection =
    vtkSmartPointer<vtkSelection>::Take(selector->GenerateSelection());
  selector->ClearBuffers();
  const vtkIdType numBlockCells = block1->GetNumberOfCells() + block2->GetNumberOfCells();
  if (CountSelectedCells(selection, quadActor) != quads->GetNumberOfCells() ||
    CountSelectedCells(selection, mixedActor) != mixed->GetNumberOfCells() ||
    CountSelectedCells(selection, blockActor) != numBlockCells ||
    CountSelectedCells(selection, hiddenActor) != 0)
  {
    vtkLogF(ERROR, "The selection of the whole window does not hold every visible cell.");
    failures++;
  }

  renderer->SetWorldPoint(0.5, 1.7, 0.0, 1.0);
  renderer->WorldToDisplay();
  vtkAssemblyPath* path =
    renderer->PickProp(renderer->GetDisplayPoint()[0], renderer->GetDisplayPoint()[1]);
  if (!path || path->GetFirstNode()->GetViewProp() != quadActor)
  {
    vtkLogF(ERROR, "PickProp() did not return the prop under the pixel.");
    failures++;
  }
  if (renderer->PickProp(1.0, 1.0))
  {
    vtkLogF(ERROR, "PickProp() returned a prop for a background pixel.");
    failures++;
  }

  // The frame after a selection has to be the scene again, not the ids.
  renderer->SetBackground(0.0, 0.0, 0.5);
  renWin->Render();
  unsigned char* pixels = renWin->GetPixelData(0, 0, 0, 0, 0);
  if (pixels[2] < 100)
  {
    vtkLogF(ERROR, "The frame after a selection does not show the scene.");
    failures++;
  }
  delete[] pixels;

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
