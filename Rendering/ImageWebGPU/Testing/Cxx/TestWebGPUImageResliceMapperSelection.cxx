// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// vtkHardwareSelector must find the vtkImageSlice that vtkWebGPUImageResliceMapper drew, and the
// point or the cell of the image under the selected pixels.

#include "vtkActor.h"
#include "vtkAssembly.h"
#include "vtkCamera.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkImageProperty.h"
#include "vtkImageResliceMapper.h"
#include "vtkImageSlice.h"
#include "vtkImageStack.h"
#include "vtkInformation.h"
#include "vtkLODProp3D.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPolyDataMapper.h"
#include "vtkRTAnalyticSource.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkWebGPUImageResliceMapper.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
const int Dimensions[3] = { 20, 16, 10 };

// Select the pixels around the world position (\a x, \a y, \a z) and say whether the selection
// is \a expectedId of \a slice.
bool SelectAt(vtkRenderer* renderer, vtkProp* slice, int association, double x, double y, double z,
  vtkIdType expectedId, const char* what)
{
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  double display[3];
  renderer->GetDisplayPoint(display);
  const int px = static_cast<int>(display[0]);
  const int py = static_cast<int>(display[1]);

  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(association);
  selector->SetArea(px - 1, py - 1, px + 1, py + 1);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  if (selection == nullptr || selection->GetNumberOfNodes() != 1)
  {
    std::cout << "FAILED " << what << ": expected one selection node, got "
              << (selection != nullptr ? selection->GetNumberOfNodes() : 0) << "\n";
    return false;
  }
  vtkSelectionNode* node = selection->GetNode(0);
  auto* ids = vtkIdTypeArray::SafeDownCast(node->GetSelectionList());
  const bool rightProp = node->GetProperties()->Get(vtkSelectionNode::PROP()) == slice;
  const bool rightId =
    ids != nullptr && ids->GetNumberOfTuples() == 1 && ids->GetValue(0) == expectedId;
  if (!rightProp || !rightId)
  {
    std::cout << "FAILED " << what << ": prop " << (rightProp ? "found" : "not found")
              << ", expected id " << expectedId << ", got";
    for (vtkIdType i = 0; ids != nullptr && i < ids->GetNumberOfTuples(); ++i)
    {
      std::cout << " " << ids->GetValue(i);
    }
    std::cout << "\n";
    return false;
  }
  std::cout << "passed " << what << "\n";
  return true;
}

// Say whether nothing is selected in the pixels around the world position (\a x, \a y, \a z).
bool SelectsNothing(
  vtkRenderer* renderer, int association, double x, double y, double z, const char* what)
{
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  double display[3];
  renderer->GetDisplayPoint(display);
  const int px = static_cast<int>(display[0]);
  const int py = static_cast<int>(display[1]);

  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(association);
  selector->SetArea(px - 1, py - 1, px + 1, py + 1);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  const bool nothing = selection != nullptr && selection->GetNumberOfNodes() == 0;
  std::cout << (nothing ? "passed " : "FAILED ") << what << "\n";
  return nothing;
}
}

int TestWebGPUImageResliceMapperSelection(int, char*[])
{
  vtkNew<vtkImageData> image;
  image->SetDimensions(Dimensions);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  unsigned char* voxels = static_cast<unsigned char*>(image->GetScalarPointer());
  for (int i = 0; i < Dimensions[0] * Dimensions[1] * Dimensions[2]; ++i)
  {
    voxels[i] = static_cast<unsigned char>(40 + (i * 7) % 200);
  }

  vtkNew<vtkImageResliceMapper> created;
  auto* mapper = vtkWebGPUImageResliceMapper::SafeDownCast(created);
  if (mapper == nullptr)
  {
    std::cout << "FAILED: the factory did not return the WebGPU mapper\n";
    return EXIT_FAILURE;
  }
  mapper->SetInputData(image);
  mapper->SliceFacesCameraOn();
  mapper->SliceAtFocalPointOn();
  mapper->JumpToNearestSliceOn();

  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(mapper);
  slice->GetProperty()->SetInterpolationTypeToNearest();

  vtkNew<vtkRenderer> renderer;
  renderer->AddViewProp(slice);
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(300, 300);
  window->AddRenderer(renderer);

  // Look down the z axis at the slice k = 4.
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  renderer->ResetCamera();
  double focalPoint[3];
  camera->GetFocalPoint(focalPoint);
  camera->SetFocalPoint(focalPoint[0], focalPoint[1], 4.0);
  camera->SetPosition(focalPoint[0], focalPoint[1], 60.0);
  camera->SetViewUp(0.0, 1.0, 0.0);
  renderer->ResetCameraClippingRange();
  window->Render();
  if (!mapper->GetGPUResliceActive())
  {
    std::cout << "FAILED: the image was not sliced on the GPU\n";
    return EXIT_FAILURE;
  }

  bool passed = true;
  // The point (7, 5, 4).
  const vtkIdType pointId = 7 + Dimensions[0] * (5 + Dimensions[1] * 4);
  passed &= SelectAt(
    renderer, slice, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0, pointId, "a point");
  // The middle of the cell (12, 9, 4), with no frame since the one the selector drew for the
  // points. vtkWebGPUHardwareSelector draws an ordinary frame itself before it reads cell ids.
  const vtkIdType cellId = 12 + (Dimensions[0] - 1) * (9 + (Dimensions[1] - 1) * 4);
  passed &= SelectAt(
    renderer, slice, vtkDataObject::FIELD_ASSOCIATION_CELLS, 12.5, 9.5, 4.0, cellId, "a cell");

  // Nothing is selected next to the image.
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
  selector->SetArea(2, 2, 6, 6);
  auto selection = vtk::TakeSmartPointer(selector->Select());
  const bool empty = selection != nullptr && selection->GetNumberOfNodes() == 0;
  std::cout << (empty ? "passed " : "FAILED ") << "nothing selected outside the image\n";
  passed &= empty;

  // Nor is the background the mapper fills the slice plane with something to select.
  mapper->BackgroundOn();
  window->Render();
  for (const int association :
    { vtkDataObject::FIELD_ASSOCIATION_CELLS, vtkDataObject::FIELD_ASSOCIATION_POINTS })
  {
    vtkNew<vtkHardwareSelector> outside;
    outside->SetRenderer(renderer);
    outside->SetFieldAssociation(association);
    outside->SetArea(2, 2, 6, 6);
    auto found = vtk::TakeSmartPointer(outside->Select());
    const bool nothing = found != nullptr && found->GetNumberOfNodes() == 0;
    std::cout << (nothing ? "passed " : "FAILED ") << "nothing selected in the background, "
              << (association == vtkDataObject::FIELD_ASSOCIATION_CELLS ? "cells" : "points")
              << "\n";
    passed &= nothing;
  }
  passed &= SelectAt(renderer, slice, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image with a background");
  mapper->BackgroundOff();

  // The frame after a selection is an ordinary one again.
  window->Render();

  // In a vtkImageStack the renderer knows the stack, not the image, so that is what the
  // selection names.
  renderer->RemoveViewProp(slice);
  vtkNew<vtkImageStack> stack;
  stack->AddImage(slice);
  renderer->AddViewProp(stack);
  window->Render();
  passed &= SelectAt(renderer, stack, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image in a stack");
  window->Render();

  // A stack is picked through its active layer, whatever is drawn on top of it. The image on
  // top has points twice as far apart, so the same place has another point id in it.
  const int coarseDimensions[3] = { 10, 8, 5 };
  vtkNew<vtkImageData> coarse;
  coarse->SetDimensions(coarseDimensions);
  coarse->SetSpacing(2.0, 2.0, 2.0);
  coarse->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  std::fill_n(static_cast<unsigned char*>(coarse->GetScalarPointer()), 10 * 8 * 5, 200);
  vtkNew<vtkImageResliceMapper> coarseMapper;
  coarseMapper->SetInputData(coarse);
  coarseMapper->SliceFacesCameraOn();
  coarseMapper->SliceAtFocalPointOn();
  vtkNew<vtkImageSlice> top;
  top->SetMapper(coarseMapper);
  top->GetProperty()->SetLayerNumber(1);
  stack->AddImage(top);
  window->Render();
  passed &= SelectAt(renderer, stack, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of the active layer under another layer");
  window->Render();

  // Something that is not pickable does not hide what is behind it from the selector.
  vtkNew<vtkSphereSource> sphereSource;
  sphereSource->SetCenter(8.0, 6.0, -20.0);
  sphereSource->SetRadius(5.0);
  sphereSource->SetThetaResolution(48);
  sphereSource->SetPhiResolution(48);
  vtkNew<vtkPolyDataMapper> sphereMapper;
  sphereMapper->SetInputConnection(sphereSource->GetOutputPort());
  vtkNew<vtkActor> sphere;
  sphere->SetMapper(sphereMapper);
  renderer->AddViewProp(sphere);
  stack->PickableOff();
  renderer->ResetCameraClippingRange();
  window->Render();
  const auto selectBehind = [&](const char* what)
  {
    renderer->SetWorldPoint(8.0, 6.0, -20.0, 1.0);
    renderer->WorldToDisplay();
    double display[3];
    renderer->GetDisplayPoint(display);
    const int px = static_cast<int>(display[0]);
    const int py = static_cast<int>(display[1]);
    vtkNew<vtkHardwareSelector> behind;
    behind->SetRenderer(renderer);
    behind->SetFieldAssociation(vtkDataObject::FIELD_ASSOCIATION_POINTS);
    behind->SetArea(px - 25, py - 25, px + 25, py + 25);
    auto found = vtk::TakeSmartPointer(behind->Select());
    bool sphereFound = false;
    bool stackFound = false;
    for (unsigned int i = 0; found != nullptr && i < found->GetNumberOfNodes(); ++i)
    {
      vtkObjectBase* prop = found->GetNode(i)->GetProperties()->Get(vtkSelectionNode::PROP());
      sphereFound |= prop == sphere;
      stackFound |= prop == stack;
    }
    const bool right = sphereFound && !stackFound;
    std::cout << (right ? "passed " : "FAILED ") << what << ": sphere "
              << (sphereFound ? "selected" : "not selected") << ", image "
              << (stackFound ? "selected" : "not selected") << "\n";
    return right;
  };
  passed &= selectBehind("what is behind an unpickable image");
  window->Render();

  // A layer that is not the active one cannot be selected, so it does not hide what is behind
  // it from the selector either, here with the active layer hidden.
  stack->PickableOn();
  slice->VisibilityOff();
  window->Render();
  passed &= selectBehind("what is behind a layer that is not the active one");
  window->Render();

  // Inside an assembly the renderer knows the assembly, which is what the selection names.
  renderer->RemoveViewProp(stack);
  renderer->RemoveViewProp(sphere);
  stack->RemoveImage(slice);
  slice->VisibilityOn();
  vtkNew<vtkAssembly> assembly;
  assembly->AddPart(slice);
  renderer->AddViewProp(assembly);
  renderer->ResetCameraClippingRange();
  window->Render();
  passed &= SelectAt(renderer, assembly, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image in an assembly");
  window->Render();

  // An image in two stacks is drawn once for each, and each time it answers to the name of the
  // stack that draws it. Only one of them can be picked here. A mapper that follows the camera
  // refuses a prop that is reached in more than one way, so this one has a fixed slice plane.
  renderer->RemoveViewProp(assembly);

  // vtkLODProp3D draws an image through a vtkImageSlice it keeps to itself. The renderer knows
  // the vtkLODProp3D, which is what the selection names. It keeps no collection of its levels
  // of detail to look the slice up in, and is the consumer of each instead.
  vtkNew<vtkImageResliceMapper> lodCreated;
  auto* lodMapper = vtkWebGPUImageResliceMapper::SafeDownCast(lodCreated);
  lodMapper->SetInputData(image);
  lodMapper->SliceFacesCameraOn();
  lodMapper->SliceAtFocalPointOn();
  lodMapper->JumpToNearestSliceOn();
  vtkNew<vtkImageProperty> lodProperty;
  lodProperty->SetInterpolationTypeToNearest();
  vtkNew<vtkLODProp3D> lod;
  lod->AddLOD(lodMapper, lodProperty, 0.0);
  renderer->AddViewProp(lod);
  window->Render();
  if (!lodMapper->GetGPUResliceActive())
  {
    std::cout << "FAILED: the image in a vtkLODProp3D was not sliced on the GPU\n";
    passed = false;
  }
  passed &= SelectAt(renderer, lod, vtkDataObject::FIELD_ASSOCIATION_CELLS, 12.5, 9.5, 4.0, cellId,
    "a cell of an image in a vtkLODProp3D");
  passed &= SelectAt(renderer, lod, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0, pointId,
    "a point of an image in a vtkLODProp3D");
  window->Render();
  renderer->RemoveViewProp(lod);

  vtkNew<vtkImageResliceMapper> fixedMapper;
  fixedMapper->SetInputData(image);
  fixedMapper->SliceFacesCameraOff();
  fixedMapper->SliceAtFocalPointOff();
  fixedMapper->ResampleToScreenPixelsOff();
  fixedMapper->GetSlicePlane()->SetOrigin(0.0, 0.0, 4.0);
  fixedMapper->GetSlicePlane()->SetNormal(0.0, 0.0, 1.0);
  vtkNew<vtkImageSlice> shared;
  shared->SetMapper(fixedMapper);
  shared->GetProperty()->SetInterpolationTypeToNearest();
  vtkNew<vtkImageStack> firstStack;
  vtkNew<vtkImageStack> secondStack;
  firstStack->AddImage(shared);
  firstStack->PickableOff();
  renderer->AddViewProp(firstStack);
  renderer->AddViewProp(secondStack);
  // The mapper also asks for its renderer when its pipeline information is first made, which
  // the renderer does for the bounds before it draws. One stack holds the image until then.
  window->Render();
  secondStack->AddImage(shared);
  window->Render();
  passed &= SelectAt(renderer, secondStack, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image in two stacks, through the second");
  window->Render();
  passed &= SelectAt(renderer, secondStack, vtkDataObject::FIELD_ASSOCIATION_CELLS, 12.5, 9.5, 4.0,
    cellId, "a cell of an image in two stacks, through the second");
  firstStack->PickableOn();
  secondStack->PickableOff();
  window->Render();
  passed &= SelectAt(renderer, firstStack, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image in two stacks, through the first");
  window->Render();

  // A stack with one image draws it in one pass, a stack with several in three. The second
  // stack gets another layer, so that the two draw the shared image in passes of other kinds.
  secondStack->AddImage(top);
  firstStack->PickableOff();
  secondStack->PickableOn();
  window->Render();
  passed &= SelectAt(renderer, secondStack, vtkDataObject::FIELD_ASSOCIATION_POINTS, 7.0, 5.0, 4.0,
    pointId, "a point of an image in two stacks, the second with two layers");
  window->Render();
  passed &= SelectAt(renderer, secondStack, vtkDataObject::FIELD_ASSOCIATION_CELLS, 12.5, 9.5, 4.0,
    cellId, "a cell of an image in two stacks, the second with two layers");
  window->Render();

  // A voxel without any opacity is not something to select, with or without a backing under
  // it, and whether the backing is drawn in the pass of the image or in one of its own.
  renderer->RemoveViewProp(firstStack);
  renderer->RemoveViewProp(secondStack);
  vtkNew<vtkImageData> holes;
  holes->SetDimensions(Dimensions);
  holes->AllocateScalars(VTK_UNSIGNED_CHAR, 2);
  auto* holeVoxels = static_cast<unsigned char*>(holes->GetScalarPointer());
  for (int i = 0; i < Dimensions[0] * Dimensions[1] * Dimensions[2]; ++i)
  {
    holeVoxels[2 * i] = 200;
    holeVoxels[2 * i + 1] = (i % Dimensions[0]) < Dimensions[0] / 2 ? 0 : 255;
  }
  vtkNew<vtkImageResliceMapper> holesMapper;
  holesMapper->SetInputData(holes);
  holesMapper->SliceFacesCameraOn();
  holesMapper->SliceAtFocalPointOn();
  vtkNew<vtkImageSlice> backed;
  backed->SetMapper(holesMapper);
  backed->GetProperty()->SetInterpolationTypeToNearest();
  backed->GetProperty()->BackingOn();
  renderer->AddViewProp(backed);
  const auto selectHoles = [&](vtkProp* named, const std::string& how)
  {
    bool right = true;
    window->Render();
    right &= SelectsNothing(renderer, vtkDataObject::FIELD_ASSOCIATION_POINTS, 4.0, 5.0, 4.0,
      ("no point of a transparent voxel, " + how).c_str());
    window->Render();
    right &= SelectsNothing(renderer, vtkDataObject::FIELD_ASSOCIATION_CELLS, 4.5, 5.5, 4.0,
      ("no cell of a transparent voxel, " + how).c_str());
    window->Render();
    right &= SelectAt(renderer, named, vtkDataObject::FIELD_ASSOCIATION_POINTS, 14.0, 5.0, 4.0,
      14 + Dimensions[0] * (5 + Dimensions[1] * 4), ("a point beside it, " + how).c_str());
    window->Render();
    right &= SelectAt(renderer, named, vtkDataObject::FIELD_ASSOCIATION_CELLS, 14.5, 5.5, 4.0,
      14 + (Dimensions[0] - 1) * (5 + (Dimensions[1] - 1) * 4),
      ("a cell beside it, " + how).c_str());
    return right;
  };
  passed &= selectHoles(backed, "backing in the pass of the image");
  renderer->RemoveViewProp(backed);
  vtkNew<vtkImageResliceMapper> coverMapper;
  coverMapper->SetInputData(coarse);
  coverMapper->SliceFacesCameraOn();
  coverMapper->SliceAtFocalPointOn();
  vtkNew<vtkImageSlice> cover;
  cover->SetMapper(coverMapper);
  cover->GetProperty()->SetLayerNumber(1);
  cover->GetProperty()->SetOpacity(0.5);
  vtkNew<vtkImageStack> backedStack;
  backedStack->AddImage(backed);
  backedStack->AddImage(cover);
  renderer->AddViewProp(backedStack);
  passed &= selectHoles(backedStack, "backing in a pass of its own");
  renderer->RemoveViewProp(backedStack);

  // An image with more points than a selection id can number, which Streaming makes possible
  // since only the part a slice needs is uploaded. Its first layers along z can be selected,
  // and nothing is selected in the others. A layer has 2048 x 2048 points here, so the ids
  // fit up to the layer 510.
  vtkNew<vtkRTAnalyticSource> largeSource;
  largeSource->SetWholeExtent(0, 2047, 0, 2047, 0, 1099);
  vtkNew<vtkImageResliceMapper> largeCreated;
  auto* largeMapper = vtkWebGPUImageResliceMapper::SafeDownCast(largeCreated);
  largeMapper->SetInputConnection(largeSource->GetOutputPort());
  largeMapper->StreamingOn();
  largeMapper->SliceFacesCameraOn();
  largeMapper->SliceAtFocalPointOn();
  vtkNew<vtkImageSlice> largeSlice;
  largeSlice->SetMapper(largeMapper);
  largeSlice->GetProperty()->SetInterpolationTypeToNearest();
  renderer->AddViewProp(largeSlice);
  const auto lookAt = [&](double z)
  {
    camera->SetFocalPoint(700.0, 500.0, z);
    camera->SetPosition(700.0, 500.0, z + 4000.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetParallelScale(10.0);
    renderer->ResetCameraClippingRange();
    window->Render();
  };
  lookAt(510.0);
  if (!largeMapper->GetGPUResliceActive())
  {
    std::cout << "FAILED: the streamed image was not sliced on the GPU\n";
    return EXIT_FAILURE;
  }
  const vtkIdType largeId = 700 + static_cast<vtkIdType>(2048) * (500 + 2048 * 510);
  passed &= SelectAt(renderer, largeSlice, vtkDataObject::FIELD_ASSOCIATION_POINTS, 700.0, 500.0,
    510.0, largeId, "a point in the last layer whose ids fit");
  lookAt(512.0);
  passed &= SelectsNothing(renderer, vtkDataObject::FIELD_ASSOCIATION_POINTS, 700.0, 500.0, 512.0,
    "no point where the ids do not fit");
  lookAt(1030.0);
  passed &= SelectsNothing(renderer, vtkDataObject::FIELD_ASSOCIATION_POINTS, 700.0, 500.0, 1030.0,
    "no point where the ids wrap around");
  window->Render();
  passed &= SelectsNothing(renderer, vtkDataObject::FIELD_ASSOCIATION_CELLS, 700.5, 500.5, 1030.0,
    "no cell where the ids wrap around");
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
