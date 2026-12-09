// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The Slang surface program writes the ids that a hardware selector reads: the cell or point,
// the prop, and the block. For composite data and glyphs it also applies the block's pickable
// flag and the offsets of the block's cells and points within its batch.
//
// Each scene is selected with the WGSL shaders and then with the Slang program, by cell and by
// point. Both have to select the same ids in the same blocks.

#include "vtkActor.h"
#include "vtkArrowSource.h"
#include "vtkCellArray.h"
#include "vtkCommand.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataObject.h"
#include "vtkGlyph3DMapper.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSelection.h"
#include "vtkSelectionNode.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkSphereSource.h"
#include "vtkStringOutputWindow.h"
#include "vtkTestErrorObserver.h"
#include "vtkTesting.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUShaderProperty.h"

#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr int Size = 300;

struct Scene
{
  vtkSmartPointer<vtkActor> Actor;
  // The flat indices of the blocks that can be selected.
  std::set<vtkIdType> Blocks;
};

struct Picked
{
  // Each selected id with the flat index of its block.
  std::set<std::pair<vtkIdType, vtkIdType>> Ids;
  std::set<vtkIdType> Blocks;
  vtkIdType Pixels = 0;
  bool OtherProp = false;
};

// A sphere with a ring of line segments around it and a vertex above each pole, so that the
// block has all three kinds of cells.
vtkSmartPointer<vtkPolyData> MixedBlock(double x, double y)
{
  vtkNew<vtkSphereSource> sphere;
  sphere->SetCenter(x, y, 0.0);
  sphere->SetRadius(0.4);
  sphere->SetThetaResolution(16);
  sphere->SetPhiResolution(12);
  sphere->Update();
  auto block = vtkSmartPointer<vtkPolyData>::New();
  block->DeepCopy(sphere->GetOutput());
  vtkPoints* points = block->GetPoints();

  vtkNew<vtkCellArray> lines;
  const vtkIdType ring = points->GetNumberOfPoints();
  const double corners[4][2] = { { -0.5, -0.5 }, { 0.5, -0.5 }, { 0.5, 0.5 }, { -0.5, 0.5 } };
  for (const auto& corner : corners)
  {
    points->InsertNextPoint(x + corner[0], y + corner[1], 0.0);
  }
  for (vtkIdType i = 0; i < 4; ++i)
  {
    const vtkIdType segment[2] = { ring + i, ring + (i + 1) % 4 };
    lines->InsertNextCell(2, segment);
  }
  block->SetLines(lines);

  vtkNew<vtkCellArray> verts;
  for (int i = 0; i < 2; ++i)
  {
    const vtkIdType vertex = points->InsertNextPoint(x + (i ? 0.25 : -0.25), y, 0.6);
    verts->InsertNextCell(1, &vertex);
  }
  block->SetVerts(verts);
  return block;
}

// Five blocks. One is hidden and one cannot be picked, so the offsets of the blocks after them
// and the pickable flag both count.
Scene Composite(vtkRenderer* renderer)
{
  vtkNew<vtkMultiBlockDataSet> blocks;
  blocks->SetNumberOfBlocks(5);
  for (unsigned int i = 0; i < 5; ++i)
  {
    blocks->SetBlock(i, MixedBlock(1.3 * (i % 3), 1.3 * (i / 3)));
  }
  vtkNew<vtkCompositePolyDataMapper> mapper;
  mapper->SetInputDataObject(blocks);
  vtkNew<vtkCompositeDataDisplayAttributes> attributes;
  mapper->SetCompositeDataDisplayAttributes(attributes);
  mapper->SetBlockVisibility(2, false);
  attributes->SetBlockPickability(blocks->GetBlock(3), false);
  auto actor = vtkSmartPointer<vtkActor>::New();
  actor->SetMapper(mapper);
  actor->GetProperty()->SetLineWidth(4);
  actor->GetProperty()->SetPointSize(8);
  renderer->AddActor(actor);
  return { actor, { 1, 3, 5 } };
}

vtkSmartPointer<vtkPolyData> GlyphPoints(double x)
{
  vtkNew<vtkSphereSource> centers;
  centers->SetCenter(x, 0.0, 0.0);
  centers->SetThetaResolution(8);
  centers->SetPhiResolution(6);
  centers->Update();
  auto output = vtkSmartPointer<vtkPolyData>::New();
  output->ShallowCopy(centers->GetOutput());
  return output;
}

Scene Glyphs(vtkRenderer* renderer, bool composite)
{
  vtkNew<vtkArrowSource> arrow;
  arrow->SetTipResolution(8);
  arrow->SetShaftResolution(8);
  vtkNew<vtkGlyph3DMapper> mapper;
  mapper->SetSourceConnection(arrow->GetOutputPort());
  mapper->SetOrientationArray("Normals");
  mapper->OrientOn();
  mapper->SetScaleFactor(0.35);
  Scene scene;
  if (composite)
  {
    // Three blocks of points. The glyphs of the second one cannot be picked.
    vtkNew<vtkMultiBlockDataSet> blocks;
    blocks->SetNumberOfBlocks(3);
    for (unsigned int i = 0; i < 3; ++i)
    {
      blocks->SetBlock(i, GlyphPoints(1.6 * i));
    }
    mapper->SetInputDataObject(blocks);
    vtkNew<vtkCompositeDataDisplayAttributes> attributes;
    attributes->SetBlockPickability(blocks->GetBlock(1), false);
    mapper->SetBlockAttributes(attributes);
    scene.Blocks = { 1, 3 };
  }
  else
  {
    mapper->SetInputData(GlyphPoints(0.0));
  }
  scene.Actor = vtkSmartPointer<vtkActor>::New();
  scene.Actor->SetMapper(mapper);
  renderer->AddActor(scene.Actor);
  return scene;
}

Picked Select(vtkRenderer* renderer, vtkProp* prop, int association)
{
  vtkNew<vtkHardwareSelector> selector;
  selector->SetRenderer(renderer);
  selector->SetFieldAssociation(association);
  selector->SetArea(0, 0, Size - 1, Size - 1);
  Picked picked;
  auto selection = vtkSmartPointer<vtkSelection>::Take(selector->Select());
  if (selection == nullptr)
  {
    return picked;
  }
  for (unsigned int i = 0; i < selection->GetNumberOfNodes(); ++i)
  {
    vtkSelectionNode* node = selection->GetNode(i);
    vtkInformation* properties = node->GetProperties();
    if (properties->Get(vtkSelectionNode::PROP()) != prop)
    {
      picked.OtherProp = true;
      continue;
    }
    const vtkIdType block = properties->Has(vtkSelectionNode::COMPOSITE_INDEX())
      ? properties->Get(vtkSelectionNode::COMPOSITE_INDEX())
      : -1;
    picked.Blocks.insert(block);
    picked.Pixels += properties->Get(vtkSelectionNode::PIXEL_COUNT());
    auto* ids = vtkArrayDownCast<vtkIdTypeArray>(node->GetSelectionList());
    for (vtkIdType j = 0; ids != nullptr && j < ids->GetNumberOfTuples(); ++j)
    {
      picked.Ids.emplace(block, ids->GetValue(j));
    }
  }
  return picked;
}

std::string Describe(const Picked& picked)
{
  std::string blocks;
  for (const vtkIdType block : picked.Blocks)
  {
    blocks += (blocks.empty() ? "" : ", ") + std::to_string(block);
  }
  return std::to_string(picked.Ids.size()) + " ids over " + std::to_string(picked.Pixels) +
    " pixels in blocks {" + blocks + "}";
}
}

int TestSlangMapperSelection(int, char*[])
{
  {
    vtkNew<vtkRenderWindow> probe;
    if (vtkWebGPURenderWindow::SafeDownCast(probe) == nullptr)
    {
      std::cerr << "This test needs the WebGPU rendering backend.\n";
      return EXIT_FAILURE;
    }
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    std::cout << "Slang is unavailable; skipping.\n";
    return VTK_SKIP_RETURN_CODE;
  }

  struct Variant
  {
    const char* Name;
    std::function<Scene(vtkRenderer*)> Build;
  };
  const Variant variants[] = {
    { "composite blocks", Composite },
    { "glyphs", [](vtkRenderer* r) { return Glyphs(r, false); } },
    { "glyphs on composite data", [](vtkRenderer* r) { return Glyphs(r, true); } },
  };
  const std::pair<const char*, int> associations[] = {
    { "cells", vtkDataObject::FIELD_ASSOCIATION_CELLS },
    { "points", vtkDataObject::FIELD_ASSOCIATION_POINTS },
  };

  vtkNew<vtkStringOutputWindow> output;
  vtkOutputWindow::SetInstance(output);
  int failures = 0;
  for (const Variant& variant : variants)
  {
    vtkNew<vtkRenderWindow> renWin;
    renWin->SetMultiSamples(0);
    renWin->SetSize(Size, Size);
    renWin->SetShowWindow(false);
    renWin->SetUseOffScreenBuffers(true);
    vtkNew<vtkRenderer> renderer;
    renWin->AddRenderer(renderer);
    const Scene scene = variant.Build(renderer);
    renderer->ResetCamera();

    vtkNew<vtkTest::ErrorObserver> observer;
    for (vtkObject* object :
      std::initializer_list<vtkObject*>{ scene.Actor.Get(), scene.Actor->GetMapper() })
    {
      object->AddObserver(vtkCommand::ErrorEvent, observer);
      object->AddObserver(vtkCommand::WarningEvent, observer);
    }
    auto* property = vtkWebGPUShaderProperty::SafeDownCast(scene.Actor->GetShaderProperty());

    for (const auto& association : associations)
    {
      property->UseSlangOff();
      renWin->Render();
      const Picked wgsl = ::Select(renderer, scene.Actor, association.second);
      property->UseSlangOn();
      renWin->Render();
      const Picked slang = ::Select(renderer, scene.Actor, association.second);

      std::vector<std::pair<vtkIdType, vtkIdType>> differing;
      std::set_symmetric_difference(wgsl.Ids.begin(), wgsl.Ids.end(), slang.Ids.begin(),
        slang.Ids.end(), std::back_inserter(differing));
      const vtkIdType pixels = std::abs(wgsl.Pixels - slang.Pixels);
      // A cell or point that covers a single pixel on a silhouette may go either way.
      const bool same = differing.size() * 200 <= wgsl.Ids.size() &&
        pixels * 1000 <= static_cast<vtkIdType>(Size) * Size;
      const bool blocks =
        (scene.Blocks.empty() || wgsl.Blocks == scene.Blocks) && wgsl.Blocks == slang.Blocks;
      const bool ok = wgsl.Ids.size() >= 20 && same && blocks && !wgsl.OtherProp &&
        !slang.OtherProp && !observer->GetError() && !observer->GetWarning() &&
        output->GetOutput().empty();
      std::cout << (ok ? "PASS " : "FAIL ") << variant.Name << " by " << association.first
                << ": WGSL selects " << ::Describe(wgsl) << ", Slang " << ::Describe(slang) << "; "
                << differing.size() << " ids differ\n";
      if (observer->GetError() || observer->GetWarning() || !output->GetOutput().empty())
      {
        std::cout << "  " << observer->GetErrorMessage() << observer->GetWarningMessage()
                  << output->GetOutput() << "\n";
      }
      failures += ok ? 0 : 1;
    }
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
