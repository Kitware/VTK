// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUHardwareSelector.h"

#include "vtkActor.h"
#include "vtkCellData.h"
#include "vtkCompositeDataSet.h"
#include "vtkCompositeDataSetRange.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkDataArray.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdList.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkPolyData.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <map>
#include <utility>

#if 0
#include "vtkImageData.h"
#include "vtkPointData.h"
#include "vtkStringFormatter.h"
#include "vtkXMLImageDataWriter.h"
#define SAVE_SELECTION                                                                             \
  do                                                                                               \
  {                                                                                                \
    vtkNew<vtkImageData> img;                                                                      \
    img->SetExtent(this->Area[0], this->Area[2], this->Area[1], this->Area[3], 0, 0);              \
    img->GetPointData()->SetScalars(this->IdBuffer);                                               \
    vtkNew<vtkXMLImageDataWriter> writer;                                                          \
    static int counter = 0;                                                                        \
    std::string filename = "selection_" + vtk::to_string(counter++) + ".vti";                      \
    writer->SetFileName(filename.c_str());                                                         \
    writer->SetInputData(img);                                                                     \
    writer->Write();                                                                               \
    vtkLog(INFO, "Saved " << filename);                                                            \
  } while (0)
#else
#define SAVE_SELECTION
#endif

VTK_ABI_NAMESPACE_BEGIN
namespace
{
// Resolve optional per-cell composite IDs on the captured rectangle.
void ApplyCompositeIds(vtkWebGPURenderer* renderer, vtkTypeUInt32Array* ids, bool pointPicking)
{
  struct Block
  {
    vtkPolyData* Mesh;
    vtkDataArray* CompositeIds;
  };
  std::map<std::pair<vtkTypeUInt32, vtkTypeUInt32>, Block> blocks;
  for (vtkTypeUInt32 i = 0; auto* prop = renderer->GetPropWithId(i); ++i)
  {
    auto* actor = vtkActor::SafeDownCast(prop);
    auto* mapper = actor ? vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper()) : nullptr;
    if (!mapper || !mapper->GetCompositeIdArrayName())
    {
      continue;
    }
    if (auto* input = vtkCompositeDataSet::SafeDownCast(mapper->GetInputDataObject(0, 0)))
    {
      for (auto node : vtk::Range(input, vtk::CompositeDataSetOptions::SkipEmptyNodes))
      {
        if (auto* mesh = vtkPolyData::SafeDownCast(node.GetDataObject()))
        {
          auto* array = mesh->GetCellData()->GetArray(mapper->GetCompositeIdArrayName());
          if (array && array->GetDataType() == VTK_UNSIGNED_INT &&
            array->GetNumberOfComponents() == 1)
          {
            blocks.emplace(std::make_pair(i + 1, node.GetFlatIndex() + 1), Block{ mesh, array });
          }
        }
      }
    }
  }
  if (blocks.empty())
  {
    return;
  }
  vtkNew<vtkIdList> cells;
  // The shader reserves zero for misses and stores each id plus one.
  for (vtkIdType i = 0; i < ids->GetNumberOfTuples(); ++i)
  {
    auto* pixel = ids->GetPointer(4 * i);
    const auto it = blocks.find({ pixel[1], pixel[2] });
    if (it == blocks.end() || pixel[0] == 0)
    {
      continue;
    }
    const auto& block = it->second;
    const auto attributeId = static_cast<vtkTypeInt64>(pixel[0]) - 1;
    auto cellId = attributeId;
    if (pointPicking)
    {
      if (attributeId >= block.Mesh->GetNumberOfPoints())
      {
        continue;
      }
      block.Mesh->GetPointCells(static_cast<vtkIdType>(attributeId), cells);
      if (cells->GetNumberOfIds() == 0)
      {
        continue;
      }
      // Break ties at shared points in VTK cell order, as with a less-equal depth test.
      cellId = *std::max_element(cells->begin(), cells->end());
    }
    if (cellId >= 0 && cellId < block.CompositeIds->GetNumberOfTuples())
    {
      const auto compositeId = block.CompositeIds->GetTuple1(static_cast<vtkIdType>(cellId));
      pixel[2] = static_cast<vtkTypeUInt32>(compositeId) + 1;
    }
  }
}
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkWebGPUHardwareSelector);

vtkWebGPUHardwareSelector::vtkWebGPUHardwareSelector() = default;

//------------------------------------------------------------------------------
vtkWebGPUHardwareSelector::~vtkWebGPUHardwareSelector() = default;

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUHardwareSelector::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
bool vtkWebGPUHardwareSelector::CaptureBuffers()
{
  auto* renderer = vtkWebGPURenderer::SafeDownCast(this->Renderer);
  if (!renderer)
  {
    vtkErrorMacro("A WebGPU renderer must be set before calling Select.");
    return false;
  }
  if (auto* wgpuRenderWindow =
        vtkWebGPURenderWindow::SafeDownCast(this->Renderer->GetRenderWindow()))
  {
    if (wgpuRenderWindow->GetNeverRendered())
    {
      // The device and the window's textures are created by its first render.
      wgpuRenderWindow->Render();
    }
    this->BeginSelection();
    // Pickability and visibility can change since the last displayed frame.
    const auto swapBuffers = wgpuRenderWindow->GetSwapBuffers();
    wgpuRenderWindow->SwapBuffersOff();
    wgpuRenderWindow->Render();
    wgpuRenderWindow->SetSwapBuffers(swapBuffers);

    // Map a subset of the IDs texture into a buffer and copy the values into this->IdBuffer.
    wgpuRenderWindow->GetIdsData(
      this->Area[0], this->Area[1], this->Area[2], this->Area[3], this->IdBuffer);
    if (!this->ActorPassOnly)
    {
      ApplyCompositeIds(renderer, this->IdBuffer,
        this->FieldAssociation == vtkDataObject::FIELD_ASSOCIATION_POINTS);
    }
    SAVE_SELECTION;
    this->BuildPropHitList(this->PixBuffer[ACTOR_PASS]);
    this->EndSelection();
    return true;
  }
  else
  {
    vtkErrorMacro(
      << "Cannot capture Ids buffer because this selector is not using a webgpu render window");
    return false;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUHardwareSelector::BeginSelection()
{
  this->Superclass::BeginSelection();
  for (int i = MIN_KNOWN_PASS; i < MAX_KNOWN_PASS + 1; ++i)
  {
    this->PixBuffer[i] = new unsigned char[1]{ static_cast<unsigned char>(i) };
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUHardwareSelector::EndSelection()
{
  this->Superclass::EndSelection();
}

//------------------------------------------------------------------------------
vtkProp* vtkWebGPUHardwareSelector::GetPropFromID(int id)
{
  // The renderer numbered the props when it drew them, so it is the only thing
  // that can undo that numbering.
  if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(this->Renderer))
  {
    return wgpuRenderer->GetPropWithId(static_cast<vtkTypeUInt32>(id));
  }
  return nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUHardwareSelector::ReleasePixBuffers()
{
  this->IdBuffer->Reset();

  this->Superclass::ReleasePixBuffers();
}

//------------------------------------------------------------------------------
int vtkWebGPUHardwareSelector::Convert(int xRelative, int yRelative, unsigned char* pb)
{
  if (!pb)
  {
    return 0;
  }
  if (this->IdBuffer->GetNumberOfValues() == 0)
  {
    vtkErrorMacro(<< "Ids are not captured!");
    return 0;
  }
  const int &x1 = this->Area[0], &x2 = this->Area[2];
  const auto queryWidth = x2 - x1 + 1;
  const std::size_t pixelOffset = yRelative * queryWidth + xRelative;
  vtkTypeUInt32 rawIds[4] = {};
  this->IdBuffer->GetTypedTuple(pixelOffset, rawIds);
  static_assert(sizeof(rawIds) == sizeof(Ids));
  const auto* const ids = reinterpret_cast<const Ids*>(rawIds);
  if (*pb == vtkHardwareSelector::ACTOR_PASS)
  {
    return ids->PropId;
  }
  else if (*pb == vtkHardwareSelector::COMPOSITE_INDEX_PASS)
  {
    return ids->CompositeId;
  }
  else if (*pb == vtkHardwareSelector::POINT_ID_HIGH24 ||
    *pb == vtkHardwareSelector::POINT_ID_LOW24)
  {
    return ids->AttributeId;
  }
  else if (*pb == vtkHardwareSelector::PROCESS_PASS)
  {
    return ids->ProcessId;
  }
  else if (*pb == vtkHardwareSelector::CELL_ID_HIGH24 || *pb == vtkHardwareSelector::CELL_ID_LOW24)
  {
    return ids->AttributeId;
  }
  else
  {
    // unimplemented.
    return 0;
  }
}

//------------------------------------------------------------------------------
vtkHardwareSelector::PixelInformation vtkWebGPUHardwareSelector::GetPixelInformation(
  const unsigned int inDisplayPosition[2], int maxDist, unsigned int outSelectedPosition[2])
{
  assert(inDisplayPosition != outSelectedPosition);
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(this->Renderer->GetRenderWindow());
  if (wgpuRenderWindow == nullptr)
  {
    return {};
  }
  if (this->IdBuffer->GetNumberOfValues() == 0)
  {
    return {};
  }

  const auto& queryXMin = this->Area[0];
  const auto& queryYMin = this->Area[1];
  const auto& queryXMax = this->Area[2];
  const auto& queryYMax = this->Area[3];
  // Simple case when maxDist = 0
  const unsigned int maxDistanceClamped = (maxDist < 0) ? 0 : static_cast<unsigned int>(maxDist);
  if (maxDistanceClamped == 0)
  {
    outSelectedPosition[0] = inDisplayPosition[0];
    outSelectedPosition[1] = inDisplayPosition[1];
    if (inDisplayPosition[0] < queryXMin || inDisplayPosition[0] > queryXMax ||
      inDisplayPosition[1] < queryYMin || inDisplayPosition[1] > queryYMax)
    {
      return {};
    }

    unsigned int displayPosition[2] = { inDisplayPosition[0] - this->Area[0],
      inDisplayPosition[1] - this->Area[1] };
    const int actorId =
      this->Convert(displayPosition[0], displayPosition[1], this->PixBuffer[ACTOR_PASS]);
    if (actorId == 0)
    {
      return {};
    }
    PixelInformation info;
    info.Valid = true;
    // undo offset from shader
    info.PropID = actorId - 1;
    info.Prop = this->GetPropFromID(info.PropID);
    if (this->ActorPassOnly)
    {
      return info;
    }
    const int compositeId =
      this->Convert(displayPosition[0], displayPosition[1], this->PixBuffer[COMPOSITE_INDEX_PASS]);
    if (compositeId == 0)
    {
      return {};
    }
    // undo offset from shader
    info.CompositeID = compositeId - 1;

    if (this->FieldAssociation == vtkDataObject::FIELD_ASSOCIATION_POINTS)
    {
      const int pointId =
        this->Convert(displayPosition[0], displayPosition[1], this->PixBuffer[POINT_ID_HIGH24]);
      if (pointId > 0)
      {
        info.AttributeID = pointId - 1;
      }
    }
    else
    {
      const int cellId =
        this->Convert(displayPosition[0], displayPosition[1], this->PixBuffer[CELL_ID_HIGH24]);
      if (cellId > 0)
      {
        info.AttributeID = cellId - 1;
      }
    }
    const int processId =
      this->Convert(displayPosition[0], displayPosition[1], this->PixBuffer[PROCESS_PASS]);
    if (processId > 0)
    {
      info.ProcessID = processId - 1;
    }
    return info;
  }
  else
  {
    // Iterate over successively growing boxes.
    // They recursively call the base case to handle single pixels.
    // Iterate over successively growing boxes.
    // They recursively call the base case to handle single pixels.
    unsigned int disp_pos[2] = { inDisplayPosition[0], inDisplayPosition[1] };
    unsigned int cur_pos[2] = { 0, 0 };
    PixelInformation info;
    info = this->GetPixelInformation(inDisplayPosition, 0, outSelectedPosition);
    if (info.Valid)
    {
      return info;
    }
    for (unsigned int dist = 1; dist < maxDistanceClamped; ++dist)
    {
      // Vertical sides of box.
      for (unsigned int y = ((disp_pos[1] > dist) ? (disp_pos[1] - dist) : 0);
           y <= disp_pos[1] + dist; ++y)
      {
        cur_pos[1] = y;
        if (disp_pos[0] >= dist)
        {
          cur_pos[0] = disp_pos[0] - dist;
          info = this->GetPixelInformation(cur_pos, 0, outSelectedPosition);
          if (info.Valid)
          {
            return info;
          }
        }
        cur_pos[0] = disp_pos[0] + dist;
        info = this->GetPixelInformation(cur_pos, 0, outSelectedPosition);
        if (info.Valid)
        {
          return info;
        }
      }
      // Horizontal sides of box.
      for (unsigned int x = ((disp_pos[0] >= dist) ? (disp_pos[0] - (dist - 1)) : 0);
           x <= disp_pos[0] + (dist - 1); ++x)
      {
        cur_pos[0] = x;
        if (disp_pos[1] >= dist)
        {
          cur_pos[1] = disp_pos[1] - dist;
          info = this->GetPixelInformation(cur_pos, 0, outSelectedPosition);
          if (info.Valid)
          {
            return info;
          }
        }
        cur_pos[1] = disp_pos[1] + dist;
        info = this->GetPixelInformation(cur_pos, 0, outSelectedPosition);
        if (info.Valid)
        {
          return info;
        }
      }
    }
  }
  // nothing hit.
  outSelectedPosition[0] = inDisplayPosition[0];
  outSelectedPosition[1] = inDisplayPosition[1];
  return PixelInformation();
}

//------------------------------------------------------------------------------
void vtkWebGPUHardwareSelector::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
