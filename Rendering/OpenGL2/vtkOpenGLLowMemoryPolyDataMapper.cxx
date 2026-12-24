// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkOpenGLLowMemoryPolyDataMapper.h"

#include "vtkAOSDataArrayTemplate.h"
#include "vtkArrayDispatch.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkConstantArray.h"
#include "vtkFloatArray.h"
#include "vtkGLSLModCamera.h"
#include "vtkGLSLModCoincidentTopology.h"
#include "vtkGLSLModLight.h"
#include "vtkGLSLModifierBase.h"
#include "vtkGLSLModifierFactory.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkLookupTable.h"
#include "vtkMatrix3x3.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLCamera.h"
#include "vtkOpenGLError.h"
#include "vtkOpenGLLowMemoryLinesAgent.h"
#include "vtkOpenGLLowMemoryPolygonsAgent.h"
#include "vtkOpenGLLowMemoryStripsAgent.h"
#include "vtkOpenGLLowMemoryVerticesAgent.h"
#include "vtkOpenGLRenderPass.h"
#include "vtkOpenGLRenderTimer.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLShaderCache.h"
#include "vtkOpenGLShaderDeclaration.h"
#include "vtkOpenGLShaderProperty.h"
#include "vtkOpenGLState.h"
#include "vtkOpenGLUniforms.h"
#include "vtkOpenGLVertexBufferObject.h"
#include "vtkOverrideAttribute.h"
#include "vtkPlaneCollection.h"
#include "vtkPointData.h"
#include "vtkPolyDataFS.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataVS.h"
#include "vtkProperty.h"
#include "vtkRenderer.h"
#include "vtkScalarsToColors.h"
#include "vtkShaderProgram.h"
#include "vtkTextureObject.h"
#include "vtkTransform.h"
#include "vtkUnsignedIntArray.h"
#include "vtk_glad.h"

#include <limits>
#include <sstream>

#include <iostream>

VTK_ABI_NAMESPACE_BEGIN

// Uncomment to print shader/color info to std::cout
// #define vtkOpenGLLowMemoryPolyDataMapper_DEBUG
namespace
{
//------------------------------------------------------------------------------
// helper to get the state of picking
int getPickState(vtkRenderer* ren)
{
  vtkHardwareSelector* selector = ren->GetSelector();
  if (selector)
  {
    return selector->GetCurrentPass();
  }

  return vtkHardwareSelector::MIN_KNOWN_PASS - 1;
}

//------------------------------------------------------------------------------
void ReplaceShaderRenderPass(std::string& vsSrc, std::string& gsSrc, std::string& fsSrc,
  vtkAbstractMapper* mapper, vtkActor* actor, bool prePass)
{
  vtkInformation* info = actor->GetPropertyKeys();
  if (info && info->Has(vtkOpenGLRenderPass::RenderPasses()))
  {
    int numRenderPasses = info->Length(vtkOpenGLRenderPass::RenderPasses());
    for (int i = 0; i < numRenderPasses; ++i)
    {
      vtkObjectBase* rpBase = info->Get(vtkOpenGLRenderPass::RenderPasses(), i);
      vtkOpenGLRenderPass* rp = static_cast<vtkOpenGLRenderPass*>(rpBase);
      if (prePass)
      {
        if (!rp->PreReplaceShaderValues(vsSrc, gsSrc, fsSrc, mapper, actor))
        {
          vtkErrorWithObjectMacro(
            mapper, "vtkOpenGLRenderPass::ReplaceShaderValues failed for " << rp->GetClassName());
        }
      }
      else
      {
        if (!rp->PostReplaceShaderValues(vsSrc, gsSrc, fsSrc, mapper, actor))
        {
          vtkErrorWithObjectMacro(
            mapper, "vtkOpenGLRenderPass::ReplaceShaderValues failed for " << rp->GetClassName());
        }
      }
    }
  }
}

//------------------------------------------------------------------------------
vtkMTimeType GetRenderPassStageMTime(vtkActor* actor, vtkInformation* lastRpInfo)
{
  vtkInformation* info = actor->GetPropertyKeys();
  vtkMTimeType renderPassMTime = 0;

  int curRenderPasses = 0;
  if (info && info->Has(vtkOpenGLRenderPass::RenderPasses()))
  {
    curRenderPasses = info->Length(vtkOpenGLRenderPass::RenderPasses());
  }

  int lastRenderPasses = 0;
  if (lastRpInfo->Has(vtkOpenGLRenderPass::RenderPasses()))
  {
    lastRenderPasses = lastRpInfo->Length(vtkOpenGLRenderPass::RenderPasses());
  }
  else // have no last pass
  {
    if (!info) // have no current pass
    {
      return 0; // short circuit
    }
  }

  // Determine the last time a render pass changed stages:
  if (curRenderPasses != lastRenderPasses)
  {
    // Number of passes changed, definitely need to update.
    // Fake the time to force an update:
    renderPassMTime = VTK_MTIME_MAX;
  }
  else
  {
    // Compare the current to the previous render passes:
    for (int i = 0; i < curRenderPasses; ++i)
    {
      vtkObjectBase* curRP = info->Get(vtkOpenGLRenderPass::RenderPasses(), i);
      vtkObjectBase* lastRP = lastRpInfo->Get(vtkOpenGLRenderPass::RenderPasses(), i);

      if (curRP != lastRP)
      {
        // Render passes have changed. Force update:
        renderPassMTime = VTK_MTIME_MAX;
        break;
      }
      else
      {
        // Render passes have not changed -- check MTime.
        vtkOpenGLRenderPass* rp = static_cast<vtkOpenGLRenderPass*>(curRP);
        renderPassMTime = std::max(renderPassMTime, rp->GetShaderStageMTime());
      }
    }
  }

  // Cache the current set of render passes for next time:
  if (info)
  {
    lastRpInfo->CopyEntry(info, vtkOpenGLRenderPass::RenderPasses());
  }
  else
  {
    lastRpInfo->Clear();
  }

  return renderPassMTime;
}
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkOpenGLLowMemoryPolyDataMapper);

//------------------------------------------------------------------------------
vtkOpenGLLowMemoryPolyDataMapper::vtkOpenGLLowMemoryPolyDataMapper()
  : TimerQuery(new vtkOpenGLRenderTimer())
{
  // turns off color map textures from vtkDrawTexturedElements. (we use our own)
  this->IncludeColormap = false;

  // Initialize agent and primitive generator function for all primitives (verts, lines, polys and
  // strips)
  this->Primitives[0].Agent.reset(new vtkOpenGLLowMemoryVerticesAgent());
  this->Primitives[0].GeneratorFunction = &(vtkCellGraphicsPrimitiveMap::ProcessVertices);

  this->Primitives[1].Agent.reset(new vtkOpenGLLowMemoryLinesAgent());
  this->Primitives[1].GeneratorFunction = &(vtkCellGraphicsPrimitiveMap::ProcessLines);

  this->Primitives[2].Agent.reset(new vtkOpenGLLowMemoryPolygonsAgent());
  this->Primitives[2].GeneratorFunction = &(vtkCellGraphicsPrimitiveMap::ProcessPolygons);

  this->Primitives[3].Agent.reset(new vtkOpenGLLowMemoryStripsAgent());
  this->Primitives[3].GeneratorFunction = &(vtkCellGraphicsPrimitiveMap::ProcessStrips);

  // Reset list of mods
  this->ResetModsToDefault();

  // Ensure the following tokens have strings in the dictionary so vtkStringToken::Data()
  // will be able to return them.
  using namespace vtk::literals;
  vtkStringToken positions = "positions";
  vtkStringToken colors = "colors";
  vtkStringToken pointNormals = "pointNormals";
  vtkStringToken tangents = "tangents";
  vtkStringToken tcoords = "tcoords";
  vtkStringToken colorTCoords = "colorTCoords";
  vtkStringToken cellNormals = "cellNormals";
  vtkStringToken vertexIdBuffer = "vertexIdBuffer";
  vtkStringToken primitiveToCellBuffer = "primitiveToCellBuffer";
  vtkStringToken edgeValueBuffer = "edgeValueBuffer";
  vtkStringToken cellIdOffset = "cellIdOffset";
  vtkStringToken vertexIdOffset = "vertexIdOffset";
  vtkStringToken edgeValueBufferOffset = "edgeValueBufferOffset";
  vtkStringToken pointIdOffset = "pointIdOffset";
  vtkStringToken primitiveIdOffset = "primitiveIdOffset";
  vtkStringToken useIndexedPointId = "useIndexedPointId";

  (void)positions;
  (void)colors;
  (void)pointNormals;
  (void)tangents;
  (void)tcoords;
  (void)colorTCoords;
  (void)cellNormals;
  (void)vertexIdBuffer;
  (void)primitiveToCellBuffer;
  (void)edgeValueBuffer;
  (void)cellIdOffset;
  (void)vertexIdOffset;
  (void)edgeValueBufferOffset;
  (void)pointIdOffset;
  (void)primitiveIdOffset;
  (void)useIndexedPointId;

  this->TimeToDraw = 0.0001; // placeholder (need anything other than 0)
}

//------------------------------------------------------------------------------
vtkOpenGLLowMemoryPolyDataMapper::~vtkOpenGLLowMemoryPolyDataMapper()
{
  if (this->InternalColorTexture)
  {
    this->InternalColorTexture->Delete();
  }
}

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkOpenGLLowMemoryPolyDataMapper::CreateOverrideAttributes()
{
  auto* platformAttribute =
    vtkOverrideAttribute::CreateAttributeChain("Platform", "Embedded", nullptr);
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "OpenGL", platformAttribute);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ShallowCopy(vtkAbstractMapper* mapper)
{
  vtkOpenGLLowMemoryPolyDataMapper* m = vtkOpenGLLowMemoryPolyDataMapper::SafeDownCast(mapper);
  if (m != nullptr)
  {
    this->SetPointIdArrayName(m->GetPointIdArrayName());
    this->SetCompositeIdArrayName(m->GetCompositeIdArrayName());
    this->SetProcessIdArrayName(m->GetProcessIdArrayName());
    this->SetCellIdArrayName(m->GetCellIdArrayName());
  }

  // Now do superclass
  this->vtkPolyDataMapper::ShallowCopy(mapper);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReleaseGraphicsResources(vtkWindow* window)
{
  if (this->InternalColorTexture)
  {
    this->InternalColorTexture->ReleaseGraphicsResources(window);
  }
  this->ReleaseResources(window);
  this->ShaderVariants.clear();
  this->TimerQuery->ReleaseGraphicsResources();
  // Reset the render timestamp so that the next render will update the buffers.
  this->RenderTimeStamp = vtkTimeStamp();
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::SwitchShaderVariant(vtkInformation* info)
{
  if (vtkOpenGLRenderPass::HaveSameRenderPasses(info, this->LastRenderPassInfo))
  {
    return;
  }

  auto SwapShaderVariant = [&](ShaderVariant& variant)
  {
    std::swap(this->ShaderProgram, variant.ShaderProgram);
    std::swap(this->ShaderProgramBuilt, variant.ShaderProgramBuilt);
    std::swap(this->ShaderBuildTimeStamp, variant.ShaderBuildTimeStamp);
    vtkOpenGLRenderPass::CopyRenderPasses(this->LastRenderPassInfo, variant.RenderPasses);
    vtkOpenGLRenderPass::CopyRenderPasses(info, this->LastRenderPassInfo);
  };

  // Look for the shader state built for these render passes
  for (auto& variant : this->ShaderVariants)
  {
    if (vtkOpenGLRenderPass::HaveSameRenderPasses(info, variant.RenderPasses))
    {
      SwapShaderVariant(variant);
      return;
    }
  }

  // Clear the existing shader variants if we have reached the maximum allowed
  constexpr size_t maxVariants = 8;
  if (this->ShaderVariants.size() >= maxVariants)
  {
    this->ShaderVariants.clear();
  }

  ShaderVariant& variant = this->ShaderVariants.emplace_back();
  SwapShaderVariant(variant);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::SetVBOShiftScaleMethod(int method)
{
  if (this->ShiftScaleMethod == method)
  {
    return;
  }
  this->ShiftScaleMethod = method;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::AddMod(const std::string& className)
{
  if (!this->ModNamesUnique.count(className))
  {
    this->ModNames.emplace_back(className);
    this->ModNamesUnique.insert(className);
  }
}

namespace
{
//------------------------------------------------------------------------------
// When new default mods are added, make sure to register them in
// vtkDGRenderResponder::ResetModsToDefault below.
constexpr std::array<std::string_view, 3> DefaultModNames = { "vtkGLSLModCamera", "vtkGLSLModLight",
  "vtkGLSLModCoincidentTopology" };
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ResetModsToDefault()
{
  // just to be sure.
  this->RemoveAllMods();
  for (const auto& mod : DefaultModNames)
  {
    this->AddMod(std::string(mod));
  }
  vtkGLSLModifierFactory::RegisterAMod(
    std::string(DefaultModNames[0]), [](void*) { return vtkGLSLModCamera::New(); });
  vtkGLSLModifierFactory::RegisterAMod(
    std::string(DefaultModNames[1]), [](void*) { return vtkGLSLModLight::New(); });
  vtkGLSLModifierFactory::RegisterAMod(
    std::string(DefaultModNames[2]), [](void*) { return vtkGLSLModCoincidentTopology::New(); });
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::AddMods(const std::vector<std::string>& classNames)
{
  for (const auto& modName : classNames)
  {
    this->AddMod(modName);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RemoveMod(const std::string& className)
{
  if (this->ModNamesUnique.count(className))
  {
    this->ModNamesUnique.erase(className);
    this->ModNames.erase(
      std::remove(this->ModNames.begin(), this->ModNames.end(), className), this->ModNames.end());
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RemoveAllMods()
{
  this->ModNamesUnique.clear();
  this->ModNames.clear();
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::IsUpToDate(vtkRenderer*, vtkActor*)
{
  if (this->RenderTimeStamp < this->GetMTime())
  {
    return false;
  }
  if (this->RenderTimeStamp < this->ShiftScaleTimeStamp)
  {
    return false;
  }
  if (!this->IsDataObjectUpToDate())
  {
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::IsDataObjectUpToDate()
{
  return this->RenderTimeStamp > this->CurrentInput->GetMTime();
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RenderPiece(vtkRenderer* renderer, vtkActor* actor)
{
  // Make sure that we have been properly initialized.
  if (renderer->GetRenderWindow()->CheckAbortStatus())
  {
    return;
  }
  this->CurrentInput = this->GetInput();

  if (this->CurrentInput == nullptr)
  {
    vtkErrorMacro(<< "No input!");
    return;
  }
  // Update upstream algorithm if we're not static.
  this->InvokeEvent(vtkCommand::StartEvent, nullptr);
  if (!this->Static)
  {
    vtkDebugMacro(<< "Updating upstream algorithm.");
    this->GetInputAlgorithm()->Update();
  }
  this->InvokeEvent(vtkCommand::EndEvent, nullptr);
  // if there are no points then we are done
  if (!this->CurrentInput->GetPoints())
  {
    vtkDebugMacro(<< "There are no points on the input mesh.");
    return;
  }
  this->ComputeCameraBasedShiftScale(renderer, actor, this->CurrentInput);
  this->ComputeShiftScaleTransform(renderer, actor);
  this->RenderPieceStart(renderer, actor);
  this->RenderPieceDraw(renderer, actor);
  this->RenderPieceFinish(renderer, actor);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RenderPieceStart(vtkRenderer* renderer, vtkActor* actor)
{
  if (this->CurrentInput)
  {
    // timer calls take time, for lots of "small" actors
    // the timer can be a big hit. So we only update
    // once per million cells or every 100 renders
    // whichever happens first
    vtkIdType numCells = this->CurrentInput->GetNumberOfCells();
    if (numCells > 0)
    {
      this->TimerQueryCounter++;
      if (this->TimerQueryCounter > 100 ||
        static_cast<double>(this->TimerQueryCounter) > 1000000.0 / numCells)
      {
        this->TimerQuery->ReusableStart();
        this->TimerQueryCounter = 0;
      }
    }
  }
  if (!this->IsUpToDate(renderer, actor))
  {
    this->DeleteTextureBuffers();
    vtkCellGraphicsPrimitiveMap::CellTypeMapperOffsets offsets;
    this->UpdateShiftScale(renderer, actor);
    this->ComputeShiftScaleTransform(renderer, actor);
    this->BindArraysToTextureBuffers(renderer, actor, offsets);
    // remove all shader declarations.
    this->ShaderDecls.clear();
    this->InstallArrayTextureShaderDeclarations();
    if (!this->IsShaderColorSourceUpToDate(actor))
    {
      this->ShaderProgram = nullptr;
    }
    if (!this->IsShaderNormalSourceUpToDate(actor))
    {
      this->ShaderProgram = nullptr;
    }
  }
  int picking = getPickState(renderer);
  if (this->LastSelectionState != picking)
  {
    this->SelectionStateTimeStamp.Modified();
    this->LastSelectionState = picking;
  }
  // render points for point picking in a special way
  // all cell types should be rendered as points
  vtkHardwareSelector* selector = renderer->GetSelector();
  this->PointPicking = false;
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
  {
    this->PointPicking = true;
  }
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
  {
    static_cast<vtkOpenGLRenderer*>(renderer)->GetState()->vtkglDepthMask(GL_FALSE);
  }
  if (selector && this->PopulateSelectionSettings)
  {
    selector->BeginRenderProp();
    if (selector->GetCurrentPass() == vtkHardwareSelector::COMPOSITE_INDEX_PASS)
    {
      selector->RenderCompositeIndex(1);
    }

    this->UpdateMaximumPointCellIds(renderer, actor);
  }
  this->UpdatePBRStateCache(renderer, actor);
  this->SwitchShaderVariant(actor->GetPropertyKeys());
  if (!this->IsShaderUpToDate(renderer, actor))
  {
    this->UpdateShaders(renderer, actor);
    this->ShaderBuildTimeStamp.Modified();
  }
  this->UpdateGLSLMods(renderer, actor);
  // If we are coloring by texture, then load the texture map.
  // Use Map as indicator, because texture hangs around.
  if (this->ColorTextureMap)
  {
    this->InternalColorTexture->Load(renderer);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RenderPieceDraw(vtkRenderer* renderer, vtkActor* actor)
{
  this->ReadyShaderProgram(renderer);
  this->SetShaderParameters(renderer, actor);
  for (auto& primitive : this->Primitives)
  {
    auto& agent = primitive.Agent;
    agent->PreDraw(renderer, actor, this);
    agent->Draw(renderer, actor, this, primitive.CellGroups);
    agent->PostDraw(renderer, actor, this);
    // vertex visibility pass
    if (actor->GetProperty()->GetVertexVisibility() && agent->ImplementsVertexVisibilityPass())
    {
      this->DrawingVertices = true; // should we UpdateShader now? it could be slow.
      agent->BeginVertexVisibilityPass();
      agent->PreDraw(renderer, actor, this);
      agent->Draw(renderer, actor, this, primitive.CellGroups);
      agent->PostDraw(renderer, actor, this);
      agent->EndVertexVisibilityPass();
      this->DrawingVertices = false;
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RenderPieceFinish(vtkRenderer* renderer, vtkActor*)
{
  vtkHardwareSelector* selector = renderer->GetSelector();
  // render points for point picking in a special way
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
  {
    static_cast<vtkOpenGLRenderer*>(renderer)->GetState()->vtkglDepthMask(GL_TRUE);
  }
  if (selector && this->PopulateSelectionSettings)
  {
    selector->EndRenderProp();
  }
  if (this->ColorTextureMap)
  {
    this->InternalColorTexture->PostRender(renderer);
  }
  // timer calls take time, for lots of "small" actors
  // the timer can be a big hit. So we assume zero time
  // for anything less than 100K cells
  if (this->TimerQueryCounter == 0)
  {
    this->TimerQuery->ReusableStop();
    this->TimeToDraw = this->TimerQuery->GetReusableElapsedSeconds();
    // If the timer is not accurate enough, set it to a small
    // time so that it is not zero
    if (this->TimeToDraw == 0.0)
    {
      this->TimeToDraw = 0.0001;
    }
  }
  this->RenderTimeStamp.Modified();
}

//------------------------------------------------------------------------------
vtkPolyDataMapper::MapperHashType vtkOpenGLLowMemoryPolyDataMapper::GenerateHash(
  vtkPolyData* polydata)
{
  int cellFlag = 0;
  vtkAbstractArray* scalars = this->GetAbstractScalars(
    polydata, this->ScalarMode, this->ArrayAccessMode, this->ArrayId, this->ArrayName, cellFlag);
  bool hasScalars = this->ScalarVisibility && (scalars != nullptr);
  bool hasPointScalars = hasScalars && !cellFlag;
  bool hasCellScalars = hasScalars && cellFlag == 1;

  bool usesPointNormals = polydata->GetPointData()->GetNormals() != nullptr;
  bool usesPointTexCoords = polydata->GetPointData()->GetTCoords() != nullptr;
  bool usesPointColorsWithTextureMaps =
    this->CanUseTextureMapForColoring(polydata) && hasPointScalars;
  bool usesPointColors = !usesPointColorsWithTextureMaps && hasPointScalars;
  bool usesCellColorTexture = !usesPointColorsWithTextureMaps && !usesPointColors && hasCellScalars;
  bool usesCellNormalTexture =
    !usesPointNormals && (polydata->GetCellData()->GetNormals() != nullptr);

  // The hash is seeded from the address of the lookup table.
  // WARNING: Technically, hash will overflow when
  //  &(lut) >= max_n_bit_ptr_address - 126, where n == 32 or n == 64
  MapperHashType hash = 0;
  // Get the lookup table.
  vtkDataArray* dataArray = vtkArrayDownCast<vtkDataArray>(scalars);
  vtkScalarsToColors* lut = nullptr;
  if (dataArray && dataArray->GetLookupTable())
  {
    lut = vtkScalarsToColors::SafeDownCast(dataArray->GetLookupTable());
  }
  else
  {
    lut = this->LookupTable;
  }
  hash = std::hash<MapperHashType>{}(reinterpret_cast<std::uintptr_t>(lut));
  hash += (usesPointColors << 1);
  hash += (usesPointNormals << 2);
  hash += (usesPointTexCoords << 3);
  hash += (usesPointColorsWithTextureMaps << 4);
  hash += (usesCellColorTexture << 5);
  hash += (usesCellNormalTexture << 6);
#ifdef vtkOpenGLLowMemoryPolyDataMapper_DEBUG
  std::cout << "hash: " << hash << " for " << polydata << '\n';
#endif
  return hash;
}

//------------------------------------------------------------------------------
vtkIdType vtkOpenGLLowMemoryPolyDataMapper::GetMaximumNumberOfTriangles(
  [[maybe_unused]] vtkRenderer* ren)
{
#ifndef GL_ES_VERSION_3_0
  vtkOpenGLRenderer* renderer = vtkOpenGLRenderer::SafeDownCast(ren);
  if (renderer)
  {
    int maxSize = -1;
    vtkOpenGLState* state = renderer->GetState();
    if (state)
    {
      state->vtkglGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxSize);
      return static_cast<vtkIdType>(maxSize);
    }
  }
#endif

  return std::numeric_limits<vtkIdType>::max();
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::BindArraysToTextureBuffers(
  vtkRenderer*, vtkActor*, vtkCellGraphicsPrimitiveMap::CellTypeMapperOffsets& offsets)
{
  auto mesh = this->CurrentInput;
  if (!mesh)
  {
    vtkWarningMacro(<< this->GetObjectDescription() << " does not have a vtkPolyData input.");
    return false;
  }
  using namespace vtk::literals;

  const auto numPoints = mesh->GetNumberOfPoints();
  const auto numCells = mesh->GetNumberOfCells();
  vtkSmartPointer<vtkDataArray> positions;
  positions = mesh->GetPoints()->GetData();
  if (this->CoordinateShiftAndScaleInUse)
  {
    vtkNew<vtkFloatArray> ssArray;
    ssArray->SetNumberOfComponents(positions->GetNumberOfComponents());
    ssArray->SetNumberOfTuples(positions->GetNumberOfTuples());
    for (vtkIdType i = 0; i < positions->GetNumberOfTuples(); ++i)
    {
      for (int c = 0; c < positions->GetNumberOfComponents(); ++c)
      {
        ssArray->SetComponent(
          i, c, (positions->GetComponent(i, c) - this->ShiftValues[c]) * this->ScaleValues[c]);
      }
    }
    positions = ssArray;
  }
  if (!positions)
  {
    vtkErrorMacro(<< "positions is null!");
    return false;
  }
  auto colors = this->GetColors(mesh);
  auto pointNormals = this->GetPointNormals(mesh);
  auto tangents = this->GetPointTangents(mesh);
  auto tCoords = this->GetTextureCoordinates(mesh);
  auto colorTCoords = this->GetColorTextureCoordinates(mesh);
  auto cellNormals = this->GetCellNormals(mesh);
  // If we are coloring by texture, then load the texture map.
  if (this->ColorTextureMap)
  {
    if (this->InternalColorTexture == nullptr)
    {
      this->InternalColorTexture = vtkOpenGLTexture::New();
      this->InternalColorTexture->RepeatOff();
    }
    this->InternalColorTexture->SetInputData(this->ColorTextureMap);
  }
  // 1. bind positions
  // Bind 3-component xyz arrays (positions, pointNormals, cellNormals) as 1-component
  // (scalar) buffers rather than vec3 ones. When the GLES texture2d emulation is in use,
  // certain hardware might not support RGB texture formats and create a new copy that has
  // and RGBA style tuples. By uploading as scalars, the shader will then do three texelFetch
  // commands to get the three XYZ values per point.
  this->AppendArrayToTexture("positions"_token, positions, /*asScalars=*/true);
  // 2, bind colors
  if (colors &&
    (colors->GetNumberOfTuples() == numPoints || colors->GetNumberOfTuples() == numCells))
  {
    this->AppendArrayToTexture("colors"_token, colors);
    this->HasColors = true;
  }
  // 3. bind pointNormals
  if (pointNormals && pointNormals->GetNumberOfTuples() == numPoints)
  {
    this->AppendArrayToTexture("pointNormals"_token, pointNormals, /*asScalars=*/true);
    this->HasPointNormals = true;
  }
  // 3. bind tangents
  if (tangents && tangents->GetNumberOfTuples() == numPoints)
  {
    this->AppendArrayToTexture("tangents"_token, tangents);
    this->HasTangents = true;
  }
  // 4. bind tcoords
  if (tCoords && tCoords->GetNumberOfTuples() == numPoints)
  {
    this->AppendArrayToTexture("tcoords"_token, tCoords);
    this->HasPointTextureCoordinates = true;
  }
  // 5. bind colorTCoords
  if (colorTCoords && colorTCoords->GetNumberOfTuples() == numPoints)
  {
    this->AppendArrayToTexture("colorTCoords"_token, colorTCoords);
  }
  // 6. bind cellNormals
  if (cellNormals && cellNormals->GetNumberOfTuples() == numCells)
  {
    this->AppendArrayToTexture("cellNormals"_token, cellNormals, /*asScalars=*/true);
    this->HasCellNormals = true;
  }
  // 7. Compute primitive indices.
  for (auto& primitive : this->Primitives)
  {
    auto& cellGroups = primitive.CellGroups;
    // can this cell group be rendered?
    const auto primDesc = primitive.GeneratorFunction(mesh);
    CellGroupInformation cellGroup;
    if ((primDesc.VertexIDs == nullptr) || (primDesc.VertexIDs->GetNumberOfValues() == 0))
    {
      cellGroup.CanRender = false;
      cellGroups.emplace_back(cellGroup);
      continue;
    }
    cellGroup.CanRender = true;
    // bind the vertex indices. this buffer holds the point ids which index into
    // polydata->GetPoints()
    this->AppendArrayToTexture("vertexIdBuffer"_token, primDesc.VertexIDs);
    if (this->UseIndexedRendering)
    {
      // Mirror the same connectivity into the (accumulating) element buffer so a
      // cell group's VertexIdOffset indexes both the vertexIdBuffer texture and
      // the element buffer identically. This appends in the same primitive order,
      // and for a batched mapper accumulates across the per-block calls (the buffer
      // is reset once in DeleteTextureBuffers). Values stay local to the mesh; the
      // shader adds pointIdOffset, exactly like the non-indexed vertexIdBuffer path.
      this->AppendElementIndexBuffer(primDesc.VertexIDs);
    }
    if ((primDesc.PrimitiveToCell != nullptr) &&
      (primDesc.PrimitiveToCell->GetNumberOfValues() > 0))
    {
      // bind the cell map. this buffer holds the cell ids per graphics primitive.
      this->AppendArrayToTexture("primitiveToCellBuffer"_token, primDesc.PrimitiveToCell);
      cellGroup.NumberOfElements = primDesc.PrimitiveToCell->GetNumberOfValues();
      cellGroup.UsesCellMapBuffer = true;
    }
    else
    {
      // fast low memory path! no need for a cell map. it is implicitly calculated from
      // cellIdOffset.
      auto placeholder = vtk::TakeSmartPointer(vtkTypeInt32Array::New());
      placeholder->SetNumberOfComponents(1);
      placeholder->InsertNextValue(0);
      this->AppendArrayToTexture("primitiveToCellBuffer"_token, placeholder);
      cellGroup.NumberOfElements = primDesc.VertexIDs->GetNumberOfValues() / primDesc.PrimitiveSize;
      cellGroup.UsesCellMapBuffer = false;
    }
    if ((primDesc.EdgeArray != nullptr) && (primDesc.EdgeArray->GetNumberOfValues() > 0))
    {
      // edgeValues need to be used to mask out edges of the triangles inside a polygon.
      this->AppendArrayToTexture("edgeValueBuffer"_token, primDesc.EdgeArray, true);
      cellGroup.UsesEdgeValueBuffer = true;
    }
    else
    {
      // fast low memory path! no need for edge values because all the polygons are triangles.
      auto placeholder = vtk::TakeSmartPointer(vtkTypeUInt8Array::New());
      placeholder->SetNumberOfComponents(1);
      placeholder->InsertNextValue(0);
      this->AppendArrayToTexture("edgeValueBuffer"_token, placeholder, true);
      cellGroup.UsesEdgeValueBuffer = false;
    }
    // apply local values on top of global offsets.
    auto& cgOffsets = cellGroup.Offsets;
    cgOffsets.CellIdOffset = offsets.CellIdOffset + primDesc.LocalCellIdOffset;
    cgOffsets.PointIdOffset = offsets.PointIdOffset;
    cgOffsets.VertexIdOffset = offsets.VertexIdOffset;
    cgOffsets.EdgeValueBufferOffset = offsets.EdgeValueBufferOffset;
    cgOffsets.PrimitiveIdOffset = offsets.PrimitiveIdOffset;

    // bump global offsets to the end of current cell group.
    offsets.VertexIdOffset += primDesc.VertexIDs->GetNumberOfValues();
    // compensate for 1 placeholder element or all number of elements.
    offsets.PrimitiveIdOffset += cellGroup.UsesCellMapBuffer ? cellGroup.NumberOfElements : 1;
    offsets.EdgeValueBufferOffset += cellGroup.UsesEdgeValueBuffer ? cellGroup.NumberOfElements : 1;
    // store the information of this particular cell group for use at the time of draw.
    cellGroups.emplace_back(cellGroup);
  }
  // bump pointIdOffset to the end of current mesh.
  offsets.PointIdOffset += mesh->GetNumberOfPoints();
  offsets.CellIdOffset += mesh->GetNumberOfCells();

  // Handle extra attributes.
  for (auto& itr : this->ExtraAttributes)
  {
    for (const std::string& arr : itr.second.DataArrayNames)
    {
      vtkDataArray* da = mesh->GetPointData()->GetArray(arr.c_str());
      this->AppendArrayToTexture(vtkStringToken(itr.first), da);
    }
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::InstallArrayTextureShaderDeclarations()
{
  using namespace vtk::literals;
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Float,
    /*attributeType=*/GLSLAttributeType::SamplerBuffer,
    /*variableName=*/"positions"_token);
  if (this->HasColors)
  {
    this->ShaderDecls.emplace_back(
      /*qualifier=*/GLSLQualifierType::Uniform,
      /*precision=*/GLSLPrecisionType::Low,
      /*dataType=*/GLSLDataType::Unsigned,
      /*attributeType=*/GLSLAttributeType::SamplerBuffer,
      /*variableName=*/"colors"_token);
  }
  if (this->HasPointNormals)
  {
    this->ShaderDecls.emplace_back(
      /*qualifier=*/GLSLQualifierType::Uniform,
      /*precision=*/GLSLPrecisionType::High,
      /*dataType=*/GLSLDataType::Float,
      /*attributeType=*/GLSLAttributeType::SamplerBuffer,
      /*variableName=*/"pointNormals"_token);
  }
  if (this->HasTangents)
  {
    this->ShaderDecls.emplace_back(
      /*qualifier=*/GLSLQualifierType::Uniform,
      /*precision=*/GLSLPrecisionType::High,
      /*dataType=*/GLSLDataType::Float,
      /*attributeType=*/GLSLAttributeType::SamplerBuffer,
      /*variableName=*/"tangents"_token);
  }
  if (this->HasCellNormals)
  {
    this->ShaderDecls.emplace_back(
      /*qualifier=*/GLSLQualifierType::Uniform,
      /*precision=*/GLSLPrecisionType::High,
      /*dataType=*/GLSLDataType::Float,
      /*attributeType=*/GLSLAttributeType::SamplerBuffer,
      /*variableName=*/"cellNormals"_token);
  }
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::SamplerBuffer,
    /*variableName=*/"vertexIdBuffer"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::SamplerBuffer,
    /*variableName=*/"primitiveToCellBuffer"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::Low,
    /*dataType=*/GLSLDataType::Unsigned,
    /*attributeType=*/GLSLAttributeType::SamplerBuffer,
    /*variableName=*/"edgeValueBuffer"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"cellIdOffset"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"vertexIdOffset"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"edgeValueBufferOffset"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"pointIdOffset"_token);
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"primitiveIdOffset"_token);
  // Hybrid-dispatch selector: 1 when the current draw is an indexed (glDrawElements)
  // surface draw, in which case gl_VertexID is already the vtk point id.
  this->ShaderDecls.emplace_back(
    /*qualifier=*/GLSLQualifierType::Uniform,
    /*precision=*/GLSLPrecisionType::High,
    /*dataType=*/GLSLDataType::Integer,
    /*attributeType=*/GLSLAttributeType::Scalar,
    /*variableName=*/"useIndexedPointId"_token);
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::ShouldUseIndexedRendering(vtkRenderer* renderer,
  vtkActor* actor, const CellGroupInformation& cellGroup, int numberOfPointsPerPrimitive,
  int numberOfPseudoPrimitivesPerElement, bool inVertexVisibilityPass) const
{
  // Master switch.
  if (!this->UseIndexedRendering)
  {
    return false;
  }
  // An element (index) buffer must have been uploaded.
  if (!this->GetUsesIndexBuffer())
  {
    return false;
  }
  // The vertex-visibility pass walks corners to emit points; keep it expanded.
  if (inVertexVisibilityPass || this->DrawingVertices)
  {
    return false;
  }
  // Any per-corner expansion (wide lines, surface-with-edges insets) replaces a
  // single connectivity entry with several emitted corners, which only the
  // sequential gl_VertexID walk of glDrawArrays can drive.
  if (numberOfPseudoPrimitivesPerElement != 1)
  {
    return false;
  }
  vtkProperty* property = (actor != nullptr) ? actor->GetProperty() : nullptr;
  if (property != nullptr && property->GetEdgeVisibility())
  {
    return false;
  }
  // Edge masking and an explicit primitive->cell map both rely on a sequential
  // gl_VertexID, which glDrawElements does not provide.
  if (cellGroup.UsesEdgeValueBuffer || cellGroup.UsesCellMapBuffer)
  {
    return false;
  }
  // Cell-sourced color/normal need the per-primitive cell id derived from the
  // corner walk; indexed drawing cannot reconstruct it in the shader.
  if (this->ShaderColorSource == ShaderColorSourceAttribute::Cell ||
    this->ShaderNormalSource == ShaderNormalSourceAttribute::Cell)
  {
    return false;
  }
  // Selection passes encode primitive/cell ids that depend on the corner walk.
  if (renderer->GetSelector() != nullptr)
  {
    return false;
  }
  // Decide per effective GL primitive (set by the agent's PreDraw). The
  // representation override already collapses into ElementType: rep POINTS makes
  // every primitive a Point draw, wide lines/wireframe become Triangle expansions
  // (excluded above via numberOfPseudoPrimitivesPerElement / EdgeVisibility).
  switch (this->ElementType)
  {
    case vtkDrawTexturedElements::ElementShape::Triangle:
      // Plain surface triangles: indexed drawing restores the post-transform
      // vertex cache for shared vertices. Wireframe draws triangles too but needs
      // the sequential walk (gl_VertexID-1/-2 reach siblings), so require SURFACE.
      if (property != nullptr)
      {
        return property->GetRepresentation() == VTK_SURFACE && numberOfPointsPerPrimitive == 3;
      }
      [[fallthrough]]; // to default
    case vtkDrawTexturedElements::ElementShape::Line:
      // Thin (1px) lines only; wide lines expand to triangles (excluded above).
      if (property != nullptr)
      {
        return property->GetLineWidth() <= 1.0;
      }
      [[fallthrough]]; // to default
    case vtkDrawTexturedElements::ElementShape::Point:
      // 1-pixel points only.
      if (property != nullptr)
      {
        return property->GetPointSize() <= 1.0;
      }
      [[fallthrough]]; // to default
    default:
      return false;
  }
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::IsShaderUpToDate(vtkRenderer* renderer, vtkActor* actor)
{
  // Have the renderpasses changed?
  if (this->ShaderBuildTimeStamp < ::GetRenderPassStageMTime(actor, this->LastRenderPassInfo))
  {
    vtkDebugMacro(<< "RenderPassStage is outdated");
    return false;
  }
  // Have the mods changed?
  auto oglRen = static_cast<vtkOpenGLRenderer*>(renderer);
  for (vtkObject* obj : *(this->GetGLSLModCollection()))
  {
    auto mod = static_cast<vtkGLSLModifierBase*>(obj);
    if (!mod->IsUpToDate(oglRen, this, actor))
    {
      vtkDebugMacro(<< mod->GetClassName() << " is outdated");
      // if any mod is outdated, entire shader program must be re-compiled.
      this->ShaderVariants.clear();
      return false;
    }
  }
  // Have the normal sources changed?
  if (!this->IsShaderNormalSourceUpToDate(actor))
  {
    return false;
  }
  // has the shader program previously been nullified and it needs to be rebuilt?
  if (this->ShaderProgram == nullptr)
  {
    return false;
  }
  // has the selection state changed?
  if (this->SelectionStateTimeStamp > this->ShaderBuildTimeStamp)
  {
    return false;
  }
  // has the pbr state changed?
  if (this->PBRStateTimeStamp > this->ShaderBuildTimeStamp)
  {
    return false;
  }
  // have the clipping planes changed?
  if (this->ClippingPlanes && this->ClippingPlanes->GetMTime() > this->ShaderBuildTimeStamp)
  {
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::DeleteTextureBuffers()
{
  // Don't destroy the texture buffers: mark them for rebuild instead. BindArraysToTextureBuffers
  // re-lists the same attributes (for the batched mapper, once per block) right after this, and
  // keeping each adapter's uploaded texture + per-sub-array layout records lets Upload() diff the
  // new arrays against the last upload and re-transfer only the blocks whose data changed. A
  // token that is not re-listed this cycle stays marked and is skipped at draw time.
  this->BeginArrayRebuild();
  // reset cell groups
  for (auto& primitive : this->Primitives)
  {
    primitive.CellGroups.clear();
  }
  // Reset the indexed-path element buffer in lockstep with the connectivity
  // textures. BindArraysToTextureBuffers re-appends to it afterwards (once per
  // block for a batched mapper), mirroring how vertexIdBuffer is concatenated.
  this->ClearElementIndexBuffer();
  // reset cache information about the samplerbuffers
  this->HasColors = false;
  this->HasPointNormals = false;
  this->HasTangents = false;
  this->HasPointTextureCoordinates = false;
  this->HasCellNormals = false;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdateShaders(vtkRenderer* renderer, vtkActor* actor)
{
  // remove existing mods.
  this->GLSLMods->RemoveAllItems();

  auto vertShader = this->GetShader(vtkShader::Vertex);
  auto fragShader = this->GetShader(vtkShader::Fragment);
  auto* sp = vtkOpenGLShaderProperty::SafeDownCast(actor->GetShaderProperty());
  if (sp->HasVertexShaderCode())
  {
    vertShader->SetSource(sp->GetVertexShaderCode());
  }
  else
  {
    vertShader->SetSource(vtkPolyDataVS);
  }

  if (sp->HasFragmentShaderCode())
  {
    fragShader->SetSource(sp->GetFragmentShaderCode());
  }
  else
  {
    fragShader->SetSource(vtkPolyDataFS);
  }
  // user specified pre replacements
  vtkOpenGLShaderProperty::ReplacementMap repMap = sp->GetAllShaderReplacements();
  for (const auto& i : repMap)
  {
    if (i.first.ReplaceFirst)
    {
      std::string ssrc = this->Shaders[i.first.ShaderType]->GetSource();
      vtkShaderProgram::Substitute(
        ssrc, i.first.OriginalValue, i.second.Replacement, i.second.ReplaceAll);
      this->Shaders[i.first.ShaderType]->SetSource(ssrc);
    }
  }
  auto vsSource = vertShader->GetSource();
  auto fsSource = fragShader->GetSource();
  this->ReplaceShaderValues(renderer, actor, vsSource, fsSource);
  auto* vu = vtkOpenGLUniforms::SafeDownCast(sp->GetVertexCustomUniforms());
  vtkShaderProgram::Substitute(vsSource, "//VTK::CustomUniforms::Dec", vu->GetDeclarations());
  auto* fu = vtkOpenGLUniforms::SafeDownCast(sp->GetFragmentCustomUniforms());
  vtkShaderProgram::Substitute(fsSource, "//VTK::CustomUniforms::Dec", fu->GetDeclarations());
  vertShader->SetSource(vsSource);
  fragShader->SetSource(fsSource);
  // user specified post replacements
  for (const auto& i : repMap)
  {
    if (!i.first.ReplaceFirst)
    {
      std::string ssrc = this->Shaders[i.first.ShaderType]->GetSource();
      vtkShaderProgram::Substitute(
        ssrc, i.first.OriginalValue, i.second.Replacement, i.second.ReplaceAll);
      this->Shaders[i.first.ShaderType]->SetSource(ssrc);
    }
  }
#ifdef vtkOpenGLLowMemoryPolyDataMapper_DEBUG
  std::cout << "VS: " << vsSource << std::endl;
  std::cout << "FS: " << fsSource << std::endl;
#endif
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::IsShaderColorSourceUpToDate(vtkActor*)
{
  auto mesh = this->CurrentInput;
  if (!mesh)
  {
    vtkWarningMacro(<< this->GetObjectDescription() << " does not have a vtkPolyData input.");
    return false;
  }
  auto colorSrc = this->DetermineShaderColorSource(mesh);
  // have the color source attribute changed? i.e, now it comes from pointdata instead of celldata?
  if (colorSrc != this->ShaderColorSource)
  {
    this->ShaderColorSource = colorSrc;
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::IsShaderNormalSourceUpToDate(vtkActor* actor)
{
  auto mesh = this->CurrentInput;
  if (!mesh)
  {
    vtkWarningMacro(<< this->GetObjectDescription() << " does not have a vtkPolyData input.");
    return false;
  }
  auto normalSrc = this->DetermineShaderNormalSource(actor, mesh);
  // have the normal source attribute changed?
  if (normalSrc != this->ShaderNormalSource)
  {
    this->ShaderNormalSource = normalSrc;
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderValues(
  vtkRenderer* renderer, vtkActor* actor, std::string& vsSource, std::string& fsSource)
{
  // Pre-pass.
  std::string emptyGS, emptyTCS, emptyTES;
  ::ReplaceShaderRenderPass(vsSource, emptyGS, fsSource, this, actor, true);
  this->ReplaceShaderPosition(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderNormal(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderColor(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderImplementationCustomUniforms(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderPointSize(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderWideLines(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderEdges(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderSelection(renderer, actor, vsSource, fsSource);
  this->ReplaceShaderClip(renderer, actor, vsSource, fsSource);
  // encapsulate the whole light stuff inside an if clause.
  vtkShaderProgram::Substitute(fsSource, "//VTK::Light::Dec",
    "//VTK::Light::Dec\n"
    "uniform int enable_lights;\n");

  std::string pbrImpl;
  if (actor->GetProperty()->GetInterpolation() == VTK_PBR)
  {
    // in case vtkEnableLights is 0, we won't apply the full PBR pipeline.
    // but we can sample albedo and apply gamma correction.
    for (auto& t : actor->GetProperty()->GetAllTextures())
    {
      if (t.first == "albedoTex")
      {
        pbrImpl = "  gl_FragData[0] *= texture(albedoTex, tcoordVCVSOutput);\n";
      }
    }
    pbrImpl += "  gl_FragData[0].rgb = pow(gl_FragData[0].rgb, vec3(1.0 / 2.2));\n";
  }

  vtkShaderProgram::Substitute(fsSource, "//VTK::Light::Impl",
    "  gl_FragData[0] = vec4(ambientColor + diffuseColor, opacity);\n" + pbrImpl +
      "   int vtkEnableLights = enable_lights;\n"
      "   if (vtkEnableLights == 0 && renderLinesAsTubes == 1 && primitiveSize == 3 && "
      "hasTubeBasisVS == 1)\n"
      "   {\n"
      "     vtkEnableLights = 1;\n"
      "   }\n"
      "   if (vtkEnableLights == 1)\n"
      "   {\n"
      "   //VTK::Light::Impl\n"
      "   }\n");
  auto oglRenderer = static_cast<vtkOpenGLRenderer*>(renderer);
  // Apply shader mods.
  for (const auto& modName : this->ModNames)
  {
    auto mod = vtk::TakeSmartPointer(vtkGLSLModifierFactory::CreateAMod(modName));
    if (auto lightMod = vtkGLSLModLight::SafeDownCast(mod))
    {
      // light mod needs additional information before it can replace shader values.
      this->UpdatePBRStateCache(renderer, actor);
      lightMod->SetUsePBRTextures(this->HasPointTextureCoordinates && !this->DrawingVertices);
      lightMod->SetUseAnisotropy(this->HasPointNormals && this->HasTangents && this->HasAnisotropy);
      lightMod->SetUseClearCoat(this->HasClearCoat);
    }
    mod->ReplaceShaderValues(
      oglRenderer, vsSource, emptyTCS, emptyTES, emptyGS, fsSource, this, actor);
    this->GetGLSLModCollection()->AddItem(mod);
  }
  this->ReplaceShaderTCoord(renderer, actor, vsSource, fsSource);
  // Post-pass.
  ::ReplaceShaderRenderPass(vsSource, emptyGS, fsSource, this, actor, false);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderPosition(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string&)
{
  std::ostringstream oss;
  for (auto& decl : this->ShaderDecls)
  {
    using namespace vtk::literals;
    // Skip pointNormals when normals are sourced from elsewhere.
    if (decl.VariableName.GetHash() == "pointNormals"_hash &&
      this->ShaderNormalSource != ShaderNormalSourceAttribute::Point)
    {
      continue;
    }
    // Skip cellNormals when normals are sourced from elsewhere.
    if (decl.VariableName.GetHash() == "cellNormals"_hash &&
      this->ShaderNormalSource != ShaderNormalSourceAttribute::Cell)
    {
      continue;
    }
    oss << decl << "\n";
  }
  // positions, pointNormals and cellNormals are bound as scalar (1-component) buffers
  // (see BindArraysToTextureBuffers).
  // As scalars, each xyz triple lives in three consecutive texels; this helper
  // reconstructs it. The samplerBuffer parameter becomes sampler2D on GLES via the global
  // samplerBuffer->sampler2D substitution in vtkOpenGLShaderCache.
  oss << "vec3 fetchTuple3(highp samplerBuffer s, int id)\n"
         "{\n"
         "  int base = id * 3;\n"
         "  return vec3(texelFetchBuffer(s, base).x,\n"
         "              texelFetchBuffer(s, base + 1).x,\n"
         "              texelFetchBuffer(s, base + 2).x);\n"
         "}\n";
  // Remove hard-coded vertexMC attribute.
  vtkShaderProgram::Substitute(vsSource, "in vec4 vertexMC;", oss.str());
  // Write code to populate the integers `pointId` and `cellId`.
  oss.str("");
  oss << R"(
  int pointId = 0;
  int primitiveId = 0;
  int cellId = 0;
  int vertexId = 0;
  bool hideLine = false;
  vec2 quadCoord = vec2(0.0);
  // compute primitive id and vertex id
)";
  if (this->DrawPointsAsQuads)
  {
    oss << R"(
  if (cellType == 1) // VTK_VERTEX drawn as one instanced 4-vertex triangle strip per vertex.
  {
    // gl_InstanceID selects the vertex, (gl_VertexID - vertexIdOffset) selects the strip corner.
    vertexId = gl_InstanceID;
    primitiveId = vertexId;
    pointId = texelFetchBuffer(vertexIdBuffer, vertexId + vertexIdOffset).x + pointIdOffset;
    int quadCorner = gl_VertexID - vertexIdOffset;
    // corners 0, 1, 2, 3 -> (-1, -1), (1, -1), (-1, 1), (1, 1). counter-clockwise triangles.
    quadCoord = vec2(float(quadCorner & 1), float(quadCorner >> 1)) * 2.0 - 1.0;
  }
  else )";
  }
  oss << R"(
  if (cellType == 1) // VTK_VERTEX
  {
    vertexId = gl_VertexID - vertexIdOffset;
    primitiveId = vertexId;
    if (useIndexedPointId == 1)
    {
      // Indexed (glDrawElements) path: gl_VertexID is already the vtk point id.
      pointId = gl_VertexID + pointIdOffset;
    }
    else
    {
    // pull the vtk point id from vertexIdBuffer
    pointId = texelFetchBuffer(vertexIdBuffer, gl_VertexID).x + pointIdOffset;
    }
  }
  else if (cellType == 3) // VTK_LINE
  {
    if (primitiveSize == 3) // thick lines
    {
      // Wide lines always use the non-indexed expansion path (sequential walk):
      // each segment expands to 6 pseudo-vertices forming a quad (2 triangles).
      // The quad geometry is recomputed in ReplaceShaderWideLines; here pointId
      // must address the correct *segment endpoint* so per-point attributes
      // (normal/color/tcoord) are fetched for the right end. The endpoint is
      // selected by the quad side, matching the QUAD[] corners there whose x is
      // {0,0,1,1,0,1}: corners 0,1,4 -> p0 (near end), corners 2,3,5 -> p1 (far).
      primitiveId = (gl_VertexID - vertexIdOffset) / 6;
      int quadCorner = (gl_VertexID - vertexIdOffset) % 6;
      int endpointSide = (quadCorner == 2 || quadCorner == 3 || quadCorner == 5) ? 1 : 0;
      // Connectivity-local index of the chosen endpoint (2 endpoints per segment).
      vertexId = 2 * primitiveId + endpointSide;
      pointId = texelFetchBuffer(vertexIdBuffer, vertexId + vertexIdOffset).x + pointIdOffset;
    }
    else
    {
      vertexId = gl_VertexID - vertexIdOffset;
      if (useIndexedPointId == 1)
      {
        // Indexed (glDrawElements) thin-line path: gl_VertexID is the vtk point id.
        pointId = gl_VertexID + pointIdOffset;
      }
      else
      {
        // pull the vtk point id from vertexIdBuffer
        pointId = texelFetchBuffer(vertexIdBuffer, gl_VertexID).x + pointIdOffset;
      }
      primitiveId = vertexId >> 1;
    }
  }
  else if (cellType == 5 && primitiveSize == 2) // VTK_TRIANGLE drawn as 3 GL_LINE (s)
  {
    int lineVertexId = gl_VertexID - vertexIdOffset;
    primitiveId = lineVertexId / 6;
    int edgeId = (lineVertexId % 6) >> 1;
    vertexId = 3 * primitiveId + (edgeId + (lineVertexId & 1)) % 3;
    pointId = texelFetchBuffer(vertexIdBuffer, vertexId + vertexIdOffset).x + pointIdOffset;
    if (usesEdgeValues == 1)
    {
      int edgeValue = int(texelFetchBuffer(edgeValueBuffer, primitiveId + edgeValueBufferOffset).x);
      hideLine = ((edgeValue >> edgeId) & 1) == 0;
    }
  }
  else if (cellType == 5) // VTK_TRIANGLE
  {
    vertexId = gl_VertexID - vertexIdOffset;
    if (useIndexedPointId == 1)
    {
      // Indexed (glDrawElements) hybrid-dispatch path: gl_VertexID is already the
      // fetched vtk point id, so use it directly instead of an extra texelFetch.
      // This path is selected only when per-primitive ids are not needed, so the
      // primitiveId/cellId computed below are unused.
      pointId = gl_VertexID + pointIdOffset;
    }
    else
    {
    // pull the vtk point id from vertexIdBuffer
    pointId = texelFetchBuffer(vertexIdBuffer, gl_VertexID).x + pointIdOffset;
    }
    primitiveId = vertexId / 3;
  }
  // fast path by default.
  cellId = primitiveId + cellIdOffset;
  // cell id can be implicitly computed from primitiveId in a fast path, low memory case.
  if (usesCellMap == 1)
  {
    // pull the vtk cell id from primitiveToCellBuffer.
    cellId = texelFetchBuffer(primitiveToCellBuffer, primitiveId + primitiveIdOffset).x + cellIdOffset;
  }
)";
  // Write code to pull coordinates.
  oss << "  vec4 vertexMC = vec4(fetchTuple3(positions, pointId), 1.0);\n";
  vtkShaderProgram::Substitute(vsSource, "//VTK::CustomBegin::Impl", oss.str());
  // Assign position vector outputs.
  vtkShaderProgram::Substitute(vsSource, "//VTK::PositionVC::Impl",
    "vertexVCVSOutput = MCVCMatrix * vertexMC;\n"
    "  gl_Position = MCDCMatrix * vertexMC;\n"
    "  // place both ends of a hidden segment outside the clip volume\n"
    "  if (hideLine) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); }\n");
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderNormal(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string& fsSource)
{
  vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
    "//VTK::Normal::Dec\n"
    "uniform float ZCalcS;\n"
    "uniform float ZCalcR;\n"
    "in vec3 tubeBasis1VS;\n"
    "in vec3 tubeBasis2VS;\n"
    "flat in int hasTubeBasisVS;\n");
  // Assign normal vector outputs.
  switch (this->ShaderNormalSource)
  {
    case ShaderNormalSourceAttribute::Point:
    {
      vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Dec",
        "//VTK::Normal::Dec\n"
        "out vec3 normalVCVSInput;");
      vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Impl",
        "  vec3 normalMC = fetchTuple3(pointNormals, pointId);\n"
        "  normalVCVSInput = normalize(normalMatrix * normalMC);\n"
        "//VTK::Normal::Impl");
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
        "//VTK::Normal::Dec\n"
        "in vec3 normalVCVSInput;\n"
        "vec3 computedNormalVCVS;\n");
      const std::string fsNormalImpl = R"(
  computedNormalVCVS = normalVCVSInput;
  vec3 vertexNormalVCVS = computedNormalVCVS;
  // Ensure normal is pointing towards the camera for points so that both
  // the back face and front face are lit by the vertex color.
  if (renderPointsAsSpheres == 1 && primitiveSize == 1)
  {
    if (pointPicking == 1)
    {
      vertexNormalVCVS = vec3(0.0, 0.0, 1.0);
    }
    else
    {
      vec2 sphereCoord = vec2(2.0 * gl_PointCoord.x - 1.0, 1.0 - 2.0 * gl_PointCoord.y);
      float len2 = dot(sphereCoord, sphereCoord);
      float lenZ = sqrt(max(0.0, 1.0 - len2));
      vertexNormalVCVS = normalize(vec3(sphereCoord, lenZ));
    }
  }
  else if (renderLinesAsTubes == 1 && primitiveSize == 3 && hasTubeBasisVS == 1)
  {
    float len2 = dot(tubeBasis1VS.xy, tubeBasis1VS.xy);
    float lenZ = clamp(sqrt(max(0.0, 1.0 - len2)), 0.0, 1.0);
    vertexNormalVCVS = normalize(tubeBasis1VS + tubeBasis2VS * lenZ);
  }
  else if (primitiveSize == 1)
  {
    vertexNormalVCVS = vec3(0.0, 0.0, 1.0);
  }
  else if (cellType == 5 && primitiveSize == 2) // VTK_TRIANGLE drawn as 3 GL_LINE (s)
  {
    if (cameraParallel == 1 ? vertexNormalVCVS.z < 0.0 : dot(vertexNormalVCVS, vertexVC.xyz) > 0.0)
    {
      vertexNormalVCVS = -vertexNormalVCVS;
    }
  }
  else if (cellType == 3 || primitiveSize == 2)
  {
    // In similar vein, enforce non-negative components for line segments
    // to ensure the backside of lines do not appear black.
    vertexNormalVCVS = abs(vertexNormalVCVS);
  }
  else if (gl_FrontFacing == false)
  {
    vertexNormalVCVS = -vertexNormalVCVS;
  }
  computedNormalVCVS = vertexNormalVCVS;
  vec3 normalVCVSOutput = vertexNormalVCVS;
//VTK::Normal::Impl)";
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl", fsNormalImpl);
      if (this->HasClearCoat)
      {
        vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
          "vec3 coatNormalVCVSOutput = computedNormalVCVS;\n"
          "//VTK::Normal::Impl");
      }
      // Write code to pull tangents if they exist.
      if (this->HasTangents)
      {
        vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Dec",
          "//VTK::Normal::Dec\n"
          "out vec3 tangentVCVS;\n");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
          "//VTK::Normal::Dec\n"
          "in vec3 tangentVCVS;\n");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
          " vec3 tangentVC = tangentVCVS;\n"
          "//VTK::Normal::Impl");
        vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Impl",
          "  vec3 tangentMC = texelFetchBuffer(tangents, pointId).xyz;\n"
          "  tangentVCVS = normalMatrix * tangentMC;");
      }
      // normal mapping
      // if we have points tangents, we need it for normal mapping, coat normal mapping and
      // anisotropy
      if (this->HasTangents && !this->DrawingVertices &&
        (this->UsesNormalMap || this->UsesCoatNormalMap || this->HasAnisotropy))
      {
        if (this->HasAnisotropy)
        {
          // We need to rotate the anisotropy direction (the tangent) by anisotropyRotation * 2 *
          // PI
          vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
            "//VTK::Normal::Dec\n"
            "uniform float anisotropyRotationUniform;\n");

          if (this->UsesRotationMap)
          {
            // Sample the texture
            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
              "  vec2 anisotropySample = texture(anisotropyTex, tcoordVCVSOutput).rg;\n"
              "  float anisotropy = anisotropySample.x * anisotropyUniform;\n"
              "  float anisotropyRotation = anisotropySample.y * anisotropyRotationUniform;\n"
              "//VTK::Normal::Impl");
          }
          else
          {
            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
              "  float anisotropy = anisotropyUniform;\n"
              "  float anisotropyRotation = anisotropyRotationUniform;\n"
              "//VTK::Normal::Impl");
          }
          vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
            "  // Rotate the anisotropy direction (tangent) around the normal with a rotation "
            "factor\n"
            "  float r2pi = anisotropyRotation * 2.0 * PI;\n"
            "  float s = - sin(r2pi);\n" // Counter clockwise (as in
                                         // OSPray)
            "  float c = cos(r2pi);\n"
            "  vec3 Nn = normalize(computedNormalVCVS);\n"
            "  tangentVC = (1.0-c) * dot(tangentVCVS,Nn) * Nn\n"
            "+ c * tangentVCVS - s * cross(Nn, tangentVCVS);\n"
            "//VTK::Normal::Impl");
        }

        vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
          "  tangentVC = normalize(tangentVC - dot(tangentVC, "
          "computedNormalVCVS) * computedNormalVCVS);\n"
          "  vec3 bitangentVC = cross(computedNormalVCVS, tangentVC);\n"
          "//VTK::Normal::Impl");

        if (this->UsesNormalMap || this->UsesCoatNormalMap)
        {
          vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
            "  mat3 tbn = mat3(tangentVC, bitangentVC, vertexNormalVCVS);\n"
            "//VTK::Normal::Impl");

          if (this->UsesNormalMap)
          {
            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
              "//VTK::Normal::Dec\n"
              "uniform float normalScaleUniform;\n");

            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
              "  vec3 normalTS = texture(normalTex, tcoordVCVSOutput).xyz * 2.0 - 1.0;\n"
              "  normalTS = normalize(normalTS * vec3(normalScaleUniform, normalScaleUniform, "
              "1.0));\n"
              "  vertexNormalVCVS = normalize(tbn * normalTS);\n"
              "  computedNormalVCVS = vertexNormalVCVS;\n"
              "//VTK::Normal::Impl");
          }
          if (this->UsesCoatNormalMap)
          {
            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
              "//VTK::Normal::Dec\n"
              "uniform float coatNormalScaleUniform;\n");

            vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
              "  vec3 coatNormalTS = texture(coatNormalTex, tcoordVCVSOutput).xyz * 2.0 - 1.0;\n"
              "  coatNormalTS = normalize(coatNormalTS * vec3(coatNormalScaleUniform, "
              "coatNormalScaleUniform, "
              "1.0));\n"
              "  coatNormalVCVSOutput = normalize(tbn * coatNormalTS);\n"
              "//VTK::Normal::Impl");
          }
        }
      }
      break;
    }
    case ShaderNormalSourceAttribute::Cell:
    {
      vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Dec",
        "//VTK::Normal::Dec\n"
        "out vec3 normalVCVSInput;");
      vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Impl",
        "vec3 normalMC = fetchTuple3(cellNormals, cellId);\n"
        "  normalVCVSInput = normalize(normalMatrix * normalMC);\n"
        "//VTK::Normal::Impl");
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
        "//VTK::Normal::Dec\n"
        "in vec3 normalVCVSInput;\n"
        "vec3 computedNormalVCVS;");
      const std::string fsCellNormalImpl = R"(
computedNormalVCVS = normalVCVSInput;
vec3 vertexNormalVCVS = computedNormalVCVS;
// Ensure normal is pointing towards the camera for points so that both
// the back face and front face are lit by the vertex color.
if (renderPointsAsSpheres == 1 && primitiveSize == 1)
{
  if (pointPicking == 1)
  {
    vertexNormalVCVS = vec3(0.0, 0.0, 1.0);
  }
  else
  {
    vec2 sphereCoord = vec2(2.0 * gl_PointCoord.x - 1.0, 1.0 - 2.0 * gl_PointCoord.y);
    float len2 = dot(sphereCoord, sphereCoord);
    float lenZ = sqrt(max(0.0, 1.0 - len2));
    vertexNormalVCVS = normalize(vec3(sphereCoord, lenZ));
  }
}
else if (renderLinesAsTubes == 1 && primitiveSize == 3 && hasTubeBasisVS == 1)
{
  float len2 = dot(tubeBasis1VS.xy, tubeBasis1VS.xy);
  float lenZ = clamp(sqrt(max(0.0, 1.0 - len2)), 0.0, 1.0);
  vertexNormalVCVS = normalize(tubeBasis1VS + tubeBasis2VS * lenZ);
}
else if (primitiveSize == 1)
{
  vertexNormalVCVS = vec3(0.0, 0.0, 1.0);
}
else if (cellType == 5 && primitiveSize == 2) // VTK_TRIANGLE drawn as 3 GL_LINE (s)
{
  if (cameraParallel == 1 ? vertexNormalVCVS.z < 0.0 : dot(vertexNormalVCVS, vertexVC.xyz) > 0.0)
  {
    vertexNormalVCVS = -vertexNormalVCVS;
  }
}
else if (primitiveSize == 2)
{
  // Enforce non-negative components for line segments to avoid dark backfaces.
  vertexNormalVCVS = abs(vertexNormalVCVS);
}
else if (gl_FrontFacing == false)
{
  vertexNormalVCVS = -vertexNormalVCVS;
}
computedNormalVCVS = vertexNormalVCVS;
vec3 normalVCVSOutput = vertexNormalVCVS;
//VTK::Normal::Impl)";
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl", fsCellNormalImpl);
      if (this->HasClearCoat)
      {
        vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl",
          "vec3 coatNormalVCVSOutput = computedNormalVCVS;\n"
          "//VTK::Normal::Impl");
      }
    }
    break;
    case ShaderNormalSourceAttribute::Primitive:
    {
      // We have no point or cell normals, so compute something.
      // Caveat: this assumes that neighboring fragments are present,
      // result is undefined (maybe NaN?) if neighbors are missing.
      // The partial derivatives are scaled by the inverse of fwidth
      // to avoid overflow or underflow in the following computations.
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Dec",
        "//VTK::Normal::Dec\n"
        "vec3 computedNormalVCVS;\n");
      vtkShaderProgram::Substitute(fsSource, "//VTK::UniformFlow::Impl",
        "float scale = 1.0/length(fwidth(vertexVC.xyz));\n"
        "  vec3 fdx = dFdx(vertexVC.xyz)*scale;\n"
        "  vec3 fdy = dFdy(vertexVC.xyz)*scale;\n"
        "  //VTK::UniformFlow::Impl\n" // For further replacements
      );
      std::ostringstream fsImpl;
      // here, orient the view coordinate normal such that it always points out of the screen.
      fsImpl << "if (renderPointsAsSpheres == 1 && primitiveSize == 1)\n"
                "{\n"
                "  if (pointPicking == 1)\n"
                "  {\n"
                "    computedNormalVCVS = vec3(0.0, 0.0, 1.0);\n"
                "  }\n"
                "  else\n"
                "  {\n"
                "    float xpos = 2.0*gl_PointCoord.x - 1.0;\n"
                "    float ypos = 1.0 - 2.0*gl_PointCoord.y;\n"
                "    float lenZ = sqrt(max(0.0, 1.0 - (xpos*xpos + ypos*ypos)));\n"
                "    computedNormalVCVS = normalize(vec3(2.0*gl_PointCoord.x - 1.0, 1.0 - "
                "2.0*gl_PointCoord.y, lenZ));\n"
                "  }\n"
                "}\n"
                "else if (primitiveSize == 1) { computedNormalVCVS = vec3(0.0, 0.0, 1.0); }\n";
      // Generate a normal for a line that is perpendicular to the line and
      // maximally aligned with the camera view direction.  Basic approach
      // is as follows.  Start with the gradients dFdx and dFdy (see above),
      // both of these gradients will point along the line but may have
      // different magnitudes and directions, either gradient might be zero.
      // Sum them to get a good measurement of the line direction vector,
      // use a dot product to check if they point in opposite directions.
      // Cross this line vector with (0, 0, 1) to get a vector orthogonal to
      // the camera view and the line, result is (lineVec.y, -lineVec.x, 0).
      // Cross this vector with the line vector again to get a normal that
      // is orthogonal to the line and maximally aligned with the camera.
      fsImpl << "else if (renderLinesAsTubes == 1 && primitiveSize == 3 && hasTubeBasisVS == 1)\n"
                "{\n"
                "  float len2 = dot(tubeBasis1VS.xy, tubeBasis1VS.xy);\n"
                "  float lenZ = clamp(sqrt(max(0.0, 1.0 - len2)), 0.0, 1.0);\n"
                "  computedNormalVCVS = normalize(tubeBasis1VS + tubeBasis2VS * lenZ);\n"
                "}\n";
      fsImpl << "else if (primitiveSize == 2)\n"
                "{\n"
                "  float addOrSubtract = (dot(fdx, fdy) >= 0.0) ? 1.0 : -1.0;\n"
                "  vec3 lineVec = addOrSubtract*fdy + fdx;\n"
                "  computedNormalVCVS = normalize(cross(vec3(lineVec.y, -lineVec.x, 0.0), "
                "lineVec));\n"
                "}\n";
      // for primitives with 3 or more points (i.e triangles and triangle strips in our
      // mapper, we don't do line loops or line strips)
      fsImpl << "else\n"
                "{\n"
                "  computedNormalVCVS = normalize(cross(fdx,fdy));\n"
                "  if (cameraParallel == 1 && computedNormalVCVS.z < 0.0) { computedNormalVCVS = "
                "-1.0*computedNormalVCVS; }\n"
                "  if (cameraParallel == 0 && dot(computedNormalVCVS,vertexVC.xyz) > 0.0) { "
                "computedNormalVCVS "
                "= -1.0*computedNormalVCVS; }\n"
                "}\n";
      fsImpl << "vec3 vertexNormalVCVS = computedNormalVCVS;\n";
      if (this->HasClearCoat)
      {
        fsImpl << "vec3 coatNormalVCVSOutput = computedNormalVCVS;\n";
      }
      fsImpl << "vec3 normalVCVSOutput = computedNormalVCVS;\n";
      fsImpl << "//VTK::Normal::Impl";
      vtkShaderProgram::Substitute(fsSource, "//VTK::Normal::Impl", fsImpl.str());
      break;
    }
    default:
      break;
  }
  std::string depthImpl;
  if (this->ShaderNormalSource == ShaderNormalSourceAttribute::Point ||
    this->ShaderNormalSource == ShaderNormalSourceAttribute::Cell)
  {
    depthImpl = R"(
computedNormalVCVS = normalVCVSInput;
gl_FragDepth = gl_FragCoord.z;
if (renderPointsAsSpheres == 1 && primitiveSize == 1)
{
  if (pointPicking == 1)
  {
    computedNormalVCVS = vec3(0.0, 0.0, 1.0);
    gl_FragDepth = gl_FragCoord.z + ZCalcS * ZCalcR;
    if (cameraParallel == 0)
    {
      float ZCalcQ = (ZCalcR - 1.0);
      gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
    }
  }
  else
  {
    vec2 sphereCoord = vec2(2.0 * gl_PointCoord.x - 1.0, 1.0 - 2.0 * gl_PointCoord.y);
    float len2 = dot(sphereCoord, sphereCoord);
    if (len2 > 1.0)
    {
      discard;
    }
    float lenZ = sqrt(max(0.0, 1.0 - len2));
    computedNormalVCVS = normalize(vec3(sphereCoord, lenZ));
    gl_FragDepth = gl_FragCoord.z + computedNormalVCVS.z * ZCalcS * ZCalcR;
    if (cameraParallel == 0)
    {
      float ZCalcQ = (computedNormalVCVS.z * ZCalcR - 1.0);
      gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
    }
  }
}
else if (renderLinesAsTubes == 1 && primitiveSize == 3 && hasTubeBasisVS == 1)
{
  float len2 = dot(tubeBasis1VS.xy, tubeBasis1VS.xy);
  float lenZ = clamp(sqrt(max(0.0, 1.0 - len2)), 0.0, 1.0);
  float denom = clamp(tubeBasis2VS.z, 0.5, 1.0);
  computedNormalVCVS = normalize(tubeBasis1VS + tubeBasis2VS * lenZ);
  gl_FragDepth = gl_FragCoord.z + lenZ * ZCalcS * ZCalcR / denom;
  if (cameraParallel == 0)
  {
    float ZCalcQ = (lenZ * ZCalcR / denom - 1.0);
    gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
  }
}
else
{
  if (primitiveSize == 1)
  {
    computedNormalVCVS = vec3(0.0, 0.0, 1.0);
  }
  else if (cellType == 5 && primitiveSize == 2) // VTK_TRIANGLE drawn as 3 GL_LINE (s)
  {
    if (cameraParallel == 1 ? computedNormalVCVS.z < 0.0 : dot(computedNormalVCVS, vertexVC.xyz) > 0.0)
    {
      computedNormalVCVS = -computedNormalVCVS;
    }
  }
  else if (cellType == 3 || primitiveSize == 2)
  {
    computedNormalVCVS = abs(computedNormalVCVS);
  }
  else if (gl_FrontFacing == false)
  {
    computedNormalVCVS = -computedNormalVCVS;
  }
  }
)";
  }
  else
  {
    depthImpl = R"(
computedNormalVCVS = vec3(0.0, 0.0, 1.0);
gl_FragDepth = gl_FragCoord.z;
if (renderPointsAsSpheres == 1 && primitiveSize == 1)
{
  vec3 sphereNormal = vec3(0.0, 0.0, 1.0);
  if (pointPicking == 1)
  {
    computedNormalVCVS = sphereNormal;
    gl_FragDepth = gl_FragCoord.z + ZCalcS * ZCalcR;
    if (cameraParallel == 0)
    {
      float ZCalcQ = (ZCalcR - 1.0);
      gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
    }
  }
  else
  {
    vec2 sphereCoord = vec2(2.0 * gl_PointCoord.x - 1.0, 1.0 - 2.0 * gl_PointCoord.y);
    float len2 = dot(sphereCoord, sphereCoord);
    if (len2 > 1.0)
    {
      discard;
    }
    float lenZ = sqrt(max(0.0, 1.0 - len2));
    sphereNormal = normalize(vec3(sphereCoord, lenZ));
    computedNormalVCVS = sphereNormal;
    gl_FragDepth = gl_FragCoord.z + sphereNormal.z * ZCalcS * ZCalcR;
    if (cameraParallel == 0)
    {
      float ZCalcQ = (sphereNormal.z * ZCalcR - 1.0);
      gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
    }
  }
}
else if (renderLinesAsTubes == 1 && primitiveSize == 3 && hasTubeBasisVS == 1)
{
  float len2 = dot(tubeBasis1VS.xy, tubeBasis1VS.xy);
  float lenZ = clamp(sqrt(max(0.0, 1.0 - len2)), 0.0, 1.0);
  float denom = clamp(tubeBasis2VS.z, 0.5, 1.0);
  computedNormalVCVS = normalize(tubeBasis1VS + tubeBasis2VS * lenZ);
  gl_FragDepth = gl_FragCoord.z + lenZ * ZCalcS * ZCalcR / denom;
  if (cameraParallel == 0)
  {
    float ZCalcQ = (lenZ * ZCalcR / denom - 1.0);
    gl_FragDepth = (ZCalcS - gl_FragCoord.z) / ZCalcQ + ZCalcS;
  }
}
)";
  }
  depthImpl += "\n//VTK::Depth::Impl";
  vtkShaderProgram::Substitute(fsSource, "//VTK::Depth::Impl", depthImpl);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderColor(
  vtkRenderer* renderer, vtkActor* actor, std::string& vsSource, std::string& fsSource)
{
  // Assign color outputs.
  std::ostringstream oss;
  // these are always defined
  std::string colorDec = R"(
uniform float intensity_ambient; // the material ambient
uniform float intensity_diffuse; // the material diffuse
uniform float intensity_opacity; // the fragment opacity
uniform float intensity_specular; // the material specular intensity
uniform vec3 color_specular; // intensity weighted color
uniform float power_specular;
uniform vec3 color_ambient; // ambient color
uniform vec3 color_diffuse; // diffuse color
uniform vec3 vertex_color; // vertex color
uniform int vertex_pass;)";
  std::string vertexPassColorImpl = R"(
  if (vertex_pass == 1)
  {
    ambientColor = intensity_ambient * vertex_color;
    diffuseColor = intensity_diffuse * vertex_color;
    specularColor = intensity_specular * vertex_color;
  })";
  std::string colorSpaceConversionImpl;
  if (actor->GetProperty()->GetInterpolation() == VTK_PBR)
  {
    // vertex/cell coloring needs proper linear conversion for PBR
    colorSpaceConversionImpl = R"(
  ambientColor = pow(ambientColor, vec3(2.2));
  diffuseColor = pow(diffuseColor, vec3(2.2));
  specularColor = pow(specularColor, vec3(2.2));
  )";
  }
  switch (this->ShaderColorSource)
  {
    case ShaderColorSourceAttribute::Point:
    case ShaderColorSourceAttribute::Cell:
      // Write vertex shader
      vtkShaderProgram::Substitute(vsSource, "//VTK::Color::Dec", "out vec4 vertexColorVS;");
      oss.str("");
      if (this->ShaderColorSource == ShaderColorSourceAttribute::Point)
      {
        oss << "int colorID = pointId;\n";
      }
      else
      {
        oss << "int colorID = cellId;\n";
      }
      oss << "vertexColorVS = vec4(texelFetchBuffer(colors, colorID)) / vec4(255.0, 255.0, 255.0, "
             "255.0);\n";
      vtkShaderProgram::Substitute(vsSource, "//VTK::Color::Impl", oss.str());
      // Write fragment shader
      oss.str("");
      oss << colorDec << "\n"
          << "in vec4 vertexColorVS;\n";
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Dec", oss.str());
      oss.str("");
      oss << R"(
  vec3 ambientColor = intensity_ambient * vertexColorVS.rgb;
  vec3 diffuseColor = intensity_diffuse * vertexColorVS.rgb;
  vec3 specularColor = intensity_specular * color_specular;
  float specularPower = power_specular;
  float opacity = intensity_opacity * vertexColorVS.a;
)";
      oss << vertexPassColorImpl;
      oss << colorSpaceConversionImpl;
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Impl", oss.str());
      break;
    case ShaderColorSourceAttribute::PointTexture:
      // TODO: Handle texture coordinate transforms and populate tcoordVCVSOutput from vertex
      // shader.
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Dec", colorDec);
      oss.str("");
      oss << R"(
  vec4 texColor = texture(colortexture, colorTCoordVCVSOutput.st);
  vec3 ambientColor = intensity_ambient * texColor.rgb;
  vec3 diffuseColor = intensity_diffuse * texColor.rgb;
  vec3 specularColor = intensity_specular * color_specular;
  float specularPower = power_specular;
  float opacity = intensity_opacity * texColor.a;
)";
      oss << vertexPassColorImpl;
      oss << colorSpaceConversionImpl;
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Impl", oss.str());
      break;
    case ShaderColorSourceAttribute::Uniform:
    default:
    {
      auto oglRen = static_cast<vtkOpenGLRenderer*>(renderer);
      auto stats = vtkGLSLModLight::GetBasicLightStats(oglRen, actor);
      std::string colorImpl;
      colorImpl += "  vec3 specularColor = intensity_specular * color_specular;\n"
                   "  float specularPower = power_specular;\n";

      colorImpl += "  vec3 ambientColor = intensity_ambient * color_ambient;\n"
                   "  vec3 diffuseColor = intensity_diffuse * color_diffuse;\n"
                   "  float opacity = intensity_opacity;\n";
      colorImpl += vertexPassColorImpl;
      if (actor->GetBackfaceProperty())
      {
        colorDec += "uniform float intensity_opacity_bf; // the fragment opacity\n"
                    "uniform float intensity_ambient_bf; // the material ambient\n"
                    "uniform float intensity_diffuse_bf; // the material diffuse\n"
                    "uniform vec3 color_ambient_bf; // ambient material color\n"
                    "uniform vec3 color_diffuse_bf; // diffuse material color\n";
        if (stats.Complexity > 0)
        {
          colorDec += "uniform float intensity_specular_bf; // the material specular intensity\n"
                      "uniform vec3 color_specular_bf; // intensity weighted color\n"
                      "uniform float power_specular_bf;\n";
          colorImpl += "  if (vertex_pass != 1 && primitiveSize > 2) {\n"
                       "    if (gl_FrontFacing == false) {\n"
                       "      ambientColor = intensity_ambient_bf * color_ambient_bf;\n"
                       "      diffuseColor = intensity_diffuse_bf * color_diffuse_bf;\n"
                       "      specularColor = intensity_specular_bf * color_specular_bf;\n"
                       "      specularPower = power_specular_bf;\n"
                       "      opacity = intensity_opacity_bf;\n"
                       "   }\n"
                       " }\n";
        }
        else
        {
          colorImpl += "  if (vertex_pass != 1 && primitiveSize > 2) {\n"
                       "    if (gl_FrontFacing == false) {\n"
                       "      ambientColor = intensity_ambient_bf * color_ambient_bf;\n"
                       "      diffuseColor = intensity_diffuse_bf * color_diffuse_bf;\n"
                       "      opacity = intensity_opacity_bf;\n"
                       "   }\n"
                       " }\n";
        }
      }
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Dec", colorDec);
      vtkShaderProgram::Substitute(fsSource, "//VTK::Color::Impl", colorImpl);
      break;
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderImplementationCustomUniforms(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string& fsSource)
{
  // Sends primitiveSize as a uniform
  vtkShaderProgram::Substitute(vsSource, "//VTK::CustomUniforms::Dec",
    "//VTK::CustomUniforms::Dec\n"
    "uniform highp int primitiveSize;\n"
    "uniform highp int usesEdgeValues;\n"
    "uniform highp int usesCellMap;\n"
    "uniform highp int cellType;\n"
    "uniform highp int pointCount;\n"
    "uniform highp int renderPointsAsSpheres;\n"
    "uniform highp int renderLinesAsTubes;\n"
    "uniform highp int pointPicking;\n");
  vtkShaderProgram::Substitute(fsSource, "//VTK::CustomUniforms::Dec",
    "//VTK::CustomUniforms::Dec\n"
    "uniform highp int primitiveSize;\n"
    "uniform highp int usesEdgeValues;\n"
    "uniform highp int cellType;\n"
    "uniform highp int renderPointsAsSpheres;\n"
    "uniform highp int renderLinesAsTubes;\n"
    "uniform highp int pointPicking;\n");
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderPointSize(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string&)
{
  // Point size
  vtkShaderProgram::Substitute(vsSource, "//VTK::PointSizeGLES30::Dec", "uniform float pointSize;");
  vtkShaderProgram::Substitute(
    vsSource, "//VTK::PointSizeGLES30::Impl", "gl_PointSize = pointSize;");
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderWideLines(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string&)
{
  vtkShaderProgram::Substitute(vsSource, "//VTK::Normal::Dec",
    "//VTK::Normal::Dec\n"
    "out vec3 tubeBasis1VS;\n"
    "out vec3 tubeBasis2VS;\n"
    "flat out int hasTubeBasisVS;\n");
  // Wide lines only when primitiveSize == 2
  vtkShaderProgram::Substitute(vsSource, "//VTK::LineWidthGLES30::Dec",
    "uniform vec4 viewportDimensions;\n"
    "uniform float lineWidth;");
  vtkShaderProgram::Substitute(vsSource, "//VTK::LineWidthGLES30::Impl",
    R"(
tubeBasis1VS = vec3(0.0);
tubeBasis2VS = vec3(0.0);
hasTubeBasisVS = 0;
if (cellType == 3 && primitiveSize == 3) // VTK_LINE rendered as 2 triangle primitives
{
  if (lineWidth > 1.0)
  {
    // for wide lines, we need to expand the line segment to a quad.
    vec2 QUAD[6] = vec2[6](
      vec2(0.0, -0.5),
      vec2(0.0, 0.5),
      vec2(1.0, -0.5),
      vec2(1.0, -0.5),
      vec2(0.0, 0.5),
      vec2(1.0, 0.5)
    );
    // Assumption: (gl_VertexID - vertexIdOffset) is always non-negative and divisible by 6 for all vertices in the expanded line.
    // If this assumption fails, it may cause out-of-bounds access or incorrect quad mapping.
    // Validate index to avoid out-of-bounds access.
    vec2 pCoord = vec2(0.0, 0.0);
    int quadIdx = (gl_VertexID - vertexIdOffset) % 6;
    if (quadIdx < 0 || quadIdx >= 6) {
      // Invalid index, fallback to first point.
      pCoord = vec2(0.0, -0.5);
    } else {
      pCoord = QUAD[quadIdx];
    }

    int p0VertexId = 2 * primitiveId + vertexIdOffset;
    int p1VertexId = p0VertexId + 1;

    int p0PointId = texelFetchBuffer(vertexIdBuffer, p0VertexId).x + pointIdOffset;
    int p1PointId = texelFetchBuffer(vertexIdBuffer, p1VertexId).x + pointIdOffset;
    vec4 p0MC = vec4(fetchTuple3(positions, p0PointId), 1.0);
    vec4 p1MC = vec4(fetchTuple3(positions, p1PointId), 1.0);
    vec4 p0VC = MCVCMatrix * p0MC;
    vec4 p1VC = MCVCMatrix * p1MC;
    // transform to view and then to clip space.
    vec4 p0_DC = MCDCMatrix * p0MC;
    vec4 p1_DC = MCDCMatrix * p1MC;
    // transform to 2-D screen plane.
    // Convert from clip space to window coordinates: win = vpMin + vpSize * ((ndc*0.5)+0.5)
    vec2 p0Screen = viewportDimensions.xy + viewportDimensions.zw * (0.5 * p0_DC.xy / p0_DC.w + 0.5);
    vec2 p1Screen = viewportDimensions.xy + viewportDimensions.zw * (0.5 * p1_DC.xy / p1_DC.w + 0.5);
    // compute the line direction vector.
    vec2 dirScreen = p1Screen - p0Screen;
    float dirLen = length(dirScreen);
    vec2 xBasis = dirLen > 1e-6 ? dirScreen / dirLen : vec2(1.0, 0.0);
    // compute the perpendicular vector to the line direction.
    vec2 yBasis = vec2(-xBasis.y, xBasis.x);
    float normalLen = length(yBasis);
    vec2 normal2D = normalLen > 1e-6 ? yBasis / normalLen : vec2(0.0, 1.0);
    vec2 p0Offset = p0Screen + pCoord.x * xBasis + pCoord.y * yBasis * lineWidth;
    vec2 p1Offset = p1Screen + pCoord.x * xBasis + pCoord.y * yBasis * lineWidth;
    vec2 p = mix(p0Offset, p1Offset, pCoord.x);
    vec4 p_DC = mix(p0_DC, p1_DC, pCoord.x);
    // compute the final position in clip space: convert window -> NDC
    vec2 ndcPos = ((p - viewportDimensions.xy) / viewportDimensions.zw) * 2.0 - 1.0;
    gl_Position = vec4(p_DC.w * ndcPos, p_DC.z, p_DC.w);
    vertexVCVSOutput = mix(p0VC, p1VC, pCoord.x);
    vec3 lineDirVec = p1VC.xyz - p0VC.xyz;
    float lineDirLen = length(lineDirVec);
    vec3 lineDirVC = lineDirLen > 1e-6 ? lineDirVec / lineDirLen : vec3(0.0, 0.0, 1.0);
    vec3 normalVC = normalize(vec3(normal2D, 0.0));
    vec3 tubeBasis2Tmp = cross(lineDirVC, normalVC);
    float tubeBasis2Len = length(tubeBasis2Tmp);
    if (tubeBasis2Len < 1e-6)
    {
      tubeBasis2Tmp = vec3(0.0, 0.0, 1.0);
      tubeBasis2Len = 1.0;
    }
    tubeBasis2Tmp = tubeBasis2Tmp / tubeBasis2Len;
    if (tubeBasis2Tmp.z < 0.0)
    {
      tubeBasis2Tmp = -tubeBasis2Tmp;
    }
    tubeBasis1VS = vec3(2.0 * pCoord.y * normal2D, 0.0);
    tubeBasis2VS = tubeBasis2Tmp;
    hasTubeBasisVS = 1;
  }
}
)");
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderEdges(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string& fsSource)
{
  // Edges and wireframe.
  vtkShaderProgram::Substitute(vsSource, "//VTK::EdgesGLES30::Dec",
    R"(flat out mat4 edgeEqn;
uniform highp int wireframe;
uniform float edgeWidth;
uniform highp int edgeVisibility;)");
  std::ostringstream vsImpl;
  vsImpl
    << R"(// only compute edge equation for provoking vertex i.e p3 in a triangle made of p1, p2, p3
  if ((((edgeVisibility == 1) || (wireframe == 1)) && (cellType == 5) && (primitiveSize == 3)) &&
    (vertexId % 3 == 2))
  {
    int p0 = texelFetchBuffer(vertexIdBuffer, gl_VertexID - 2).x + pointIdOffset;
    int p1 = texelFetchBuffer(vertexIdBuffer, gl_VertexID - 1).x + pointIdOffset;
    vec4 p0MC = vec4(fetchTuple3(positions, p0), 1.0);
    vec4 p1MC = vec4(fetchTuple3(positions, p1), 1.0);
    vec4 p0DC = MCDCMatrix * p0MC;
    vec4 p1DC = MCDCMatrix * p1MC;
    vec2 pos[4];
    pos[0] = p0DC.xy/p0DC.w;
    pos[1] = p1DC.xy/p1DC.w;
    pos[2] = gl_Position.xy/gl_Position.w;
    for(int i = 0; i < 3; ++i)
    {
      pos[i] = viewportDimensions.xy + viewportDimensions.zw * (pos[i]*vec2(0.5) + vec2(0.5));
    }
    pos[3] = pos[0];
    float ccw = sign(cross(vec3(pos[1] - pos[0], 0.0), vec3(pos[2] - pos[0], 0.0)).z);
    edgeEqn[3] = vec4(0.0);
    for (int i = 0; i < 3; i++)
    {
      vec2 a = pos[i];
      vec2 b = pos[i+1];
      if (a.x > b.x || (a.x == b.x && a.y > b.y))
      {
        a = pos[i+1];
        b = pos[i];
      }
      vec2 tmp = normalize(b - a);
      vec2 n = vec2(-tmp.y, tmp.x);
      if (abs(n.x) > abs(n.y) ? n.x < 0.0 : n.y > 0.0)
      {
        n = -n;
      }
      float d = dot(a, n);
      float s = ccw * sign(dot(n, vec2(pos[i].y - pos[i+1].y, pos[i+1].x - pos[i].x)));
      edgeEqn[i] = vec4(s * n.x, s * n.y, 0.0, -s * d);
      edgeEqn[3][i] = s;
    }
    if (usesEdgeValues == 1)
    {
      float nudge = edgeWidth + 0.5;
      int edgeValue = int(texelFetchBuffer(edgeValueBuffer, primitiveId + edgeValueBufferOffset).x);
      // all but last triangle in a polygon's implicit triangulation
      if (edgeValue < 4) edgeEqn[2].z = nudge;
      // these are triangles which have edge flag array.
      if ((edgeValue % 4) < 2) edgeEqn[1].z = nudge;
      // all but first triangle in a polygon's implicit triangulation
      if ((edgeValue % 2) < 1) edgeEqn[0].z = nudge;
    }
  })";
  vtkShaderProgram::Substitute(vsSource, "//VTK::EdgesGLES30::Impl", vsImpl.str());

  vtkShaderProgram::Substitute(fsSource, "//VTK::Edges::Dec",
    R"(flat in mat4 edgeEqn;
uniform vec3 edgeColor;
uniform float edgeOpacity;
uniform highp int wireframe;
uniform highp int edgeVisibility;
uniform float edgeWidth;
)");

  std::ostringstream fsImpl;
  fsImpl << R"(
  if ((vertex_pass != 1) && ((edgeVisibility == 1) || (wireframe == 1)) &&
    (cellType == 5) && (primitiveSize == 3)) // VTK_TRIANGLE drawn as a GL_TRIANGLE
  {
    // distance gets larger as you go inside the polygon
    float edist[3];
    edist[0] = dot(edgeEqn[0].xy, gl_FragCoord.xy) + edgeEqn[0].w;
    edist[1] = dot(edgeEqn[1].xy, gl_FragCoord.xy) + edgeEqn[1].w;
    edist[2] = dot(edgeEqn[2].xy, gl_FragCoord.xy) + edgeEqn[2].w;
    if (usesEdgeValues == 1)
    {
      if (edist[0] < -0.5 && edgeEqn[0].z > 0.0) discard;
      if (edist[1] < -0.5 && edgeEqn[1].z > 0.0) discard;
      if (edist[2] < -0.5 && edgeEqn[2].z > 0.0) discard;
      edist[0] += edgeEqn[0].z;
      edist[1] += edgeEqn[1].z;
      edist[2] += edgeEqn[2].z;
    }
    if (wireframe == 1)
    {
      // Threshold on the half width instead so each
      // triangle paints only its own half of the edge.
      float halfWidth = 0.5 * edgeWidth;
      bool onEdge = false;
      for (int i = 0; i < 3; ++i)
      {
        onEdge = onEdge ||
          (edgeEqn[3][i] > 0.0 ? edist[i] <= halfWidth : edist[i] < halfWidth);
      }
      if (!onEdge)
      {
        opacity = 0.0;
      }
    }
    else
    {
      // Legacy-consistent edge band: rely on signed edge distances with a
      // half-width offset so edges look uniform and thin.
      float emix = clamp(0.5 + 0.5 * edgeWidth - min(min(edist[0], edist[1]), edist[2]), 0.0, 1.0);
      diffuseColor = mix(diffuseColor, vec3(0.0), emix * edgeOpacity);
      ambientColor = mix(ambientColor, edgeColor, emix * edgeOpacity);
      // When lighting is enabled and tubes are requested, add a subtle
      // color-only highlight that mimics a rounded tube without touching
      // normals (safe for WebGL/ES). This matches the legacy look.
      if (enable_lights == 1 && renderLinesAsTubes == 1)
      {
        float cdist = min(edist[0], edist[1]);
        vec4 cedge = mix(edgeEqn[0], edgeEqn[1], 0.5 + 0.5 * sign(edist[0] - edist[1]));
        cedge = mix(cedge, edgeEqn[2], 0.5 + 0.5 * sign(cdist - edist[2]));
        // Small bias to match legacy rasterization steps on diagonals
        float rdist = 2.0 * min(cdist, edist[2]) / (max(edgeWidth, 1e-3) + 0.15);
        float lenZ = clamp(sqrt(max(0.0, 1.0 - rdist * rdist)), 0.0, 1.0);
        float tubeLambert = 0.3 + 0.7 * lenZ; // soften highlight to better match legacy
        vec3 tubeDiffuse = intensity_diffuse * edgeColor * tubeLambert;
        vec3 tubeAmbient = intensity_ambient * edgeColor;
        diffuseColor = mix(diffuseColor, tubeDiffuse, emix * edgeOpacity);
        ambientColor = mix(ambientColor, tubeAmbient, emix * edgeOpacity);
      }
      // Note: Avoid adjusting fragment normals here. In some normal paths,
      // normalVCVSOutput is an input varying and cannot be assigned on WebGL/ES.
    }
  }
)";
  vtkShaderProgram::Substitute(fsSource, "//VTK::Edges::Impl", fsImpl.str());
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderSelection(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string& fsSource)
{
  // selections
  if (this->LastSelectionState >= vtkHardwareSelector::MIN_KNOWN_PASS)
  {
    switch (this->LastSelectionState)
    {
      // point ID low and high are always just gl_VertexId
      case vtkHardwareSelector::POINT_ID_LOW24:
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Dec", "flat out int vertexIDVSOutput;");
        // undo the pointIdOffset addition so that selector can work with it right away.
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Impl", "  vertexIDVSOutput = pointId - pointIdOffset;");
        vtkShaderProgram::Substitute(
          fsSource, "//VTK::Picking::Dec", "flat in int vertexIDVSOutput;");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Picking::Impl",
          "  int idx = vertexIDVSOutput;\n"
          "  gl_FragData[0] = vec4(float(idx%256)/255.0, float((idx/256)%256)/255.0, "
          "float((idx/65536)%256)/255.0, 1.0);");
        break;

      case vtkHardwareSelector::POINT_ID_HIGH24:
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Dec", "flat out int vertexIDVSOutput;\n");
        // undo the pointIdOffset addition so that selector can work with it right away.
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Impl", "  vertexIDVSOutput = pointId - pointIdOffset;\n");
        vtkShaderProgram::Substitute(
          fsSource, "//VTK::Picking::Dec", "flat in int vertexIDVSOutput;\n");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Picking::Impl",
          "  int idx = vertexIDVSOutput;\n idx = ((idx & 0xff000000) >> 24);\n"
          "  gl_FragData[0] = vec4(float(idx)/255.0, 0.0, 0.0, 1.0);\n");
        break;

      // cell ID is just gl_PrimitiveID
      case vtkHardwareSelector::CELL_ID_LOW24:
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Dec", "flat out int cellIDVSOutput;");
        // undo the cellIdOffset addition so that selector can work with it right away.
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Impl", "  cellIDVSOutput = cellId - cellIdOffset;");
        vtkShaderProgram::Substitute(
          fsSource, "//VTK::Picking::Dec", "flat in int cellIDVSOutput;");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Picking::Impl",
          "  int idx = cellIDVSOutput;\n"
          "  gl_FragData[0] = vec4(float(idx%256)/255.0, float((idx/256)%256)/255.0, "
          "float((idx/65536)%256)/255.0, 1.0);");
        break;

      case vtkHardwareSelector::CELL_ID_HIGH24:
        // if (selector &&
        //     selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Dec", "flat out int cellIDVSOutput;");
        // undo the cellIdOffset addition so that selector can work with it right away.
        vtkShaderProgram::Substitute(
          vsSource, "//VTK::Picking::Impl", "  cellIDVSOutput = cellId - cellIdOffset;");
        vtkShaderProgram::Substitute(
          fsSource, "//VTK::Picking::Dec", "flat in int cellIDVSOutput;");
        vtkShaderProgram::Substitute(fsSource, "//VTK::Picking::Impl",
          "  int idx = cellIDVSOutput;\n"
          "  idx = ((idx & 0xff000000) >> 24);\n"
          "  gl_FragData[0] = vec4(float(idx)/255.0, 0.0, 0.0, 1.0);");
        break;

      default: // actor process and composite
        vtkShaderProgram::Substitute(fsSource, "//VTK::Picking::Dec", "uniform vec3 mapperIndex;");
        vtkShaderProgram::Substitute(
          fsSource, "//VTK::Picking::Impl", "  gl_FragData[0] = vec4(mapperIndex,1.0);\n");
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderTCoord(
  vtkRenderer*, vtkActor* actor, std::string& vsSource, std::string& fsSource)
{
  // Apply texture coordinates.
  std::ostringstream oss;
  // always define texture maps if we have them
  oss << "uniform bool showTexturesOnBackface;\n";
  auto textures = this->GetTextures(actor);
  for (auto it : textures)
  {
    vtkOpenGLShaderDeclaration decl = {};
    decl.AttributeType =
      it.first->GetCubeMap() ? GLSLAttributeType::SamplerCube : GLSLAttributeType::Sampler2D;
    decl.DataType = GLSLDataType::Float;
    decl.PrecisionType = GLSLPrecisionType::None;
    decl.QualifierType = GLSLQualifierType::Uniform;
    decl.VariableName = it.second;
    oss << decl << "\n";
  }
  vtkShaderProgram::Substitute(fsSource, "//VTK::TMap::Dec", oss.str());
  // now handle each texture coordinate
  // if no texture coordinates then we are done
  std::set<std::pair<std::string, std::string>> tcoordAndSamplers;
  for (const auto& it : textures)
  {
    // do we have special tcoords for this texture?
    auto tcoordAndSampler = this->GetTextureCoordinateAndSamplerBufferNames(it.second.c_str());
    const auto& tcoordname = tcoordAndSampler.first;
    const auto& samplerBufferName = tcoordAndSampler.second;
    auto texBufIter = this->Arrays.find(samplerBufferName);
    if (texBufIter == this->Arrays.end())
    {
      // vtkWarningMacro(<< "No array for " << samplerBufferName << " | " << tcoordname);
      continue;
    }
    int tcoordComps = texBufIter->second.Arrays.front()->GetNumberOfComponents();
    if (tcoordComps == 1 || tcoordComps == 2)
    {
      tcoordAndSamplers.emplace(tcoordname, samplerBufferName);
    }
  }
  // if no texture coordinates then we are done
  if (!tcoordAndSamplers.empty())
  {
    // handle texture transformation matrix and create the
    // vertex shader texture coordinate implementation
    // code for all texture coordinates.
    vtkInformation* info = actor->GetPropertyKeys();
    std::string vsimpl;
    for (const auto& it : tcoordAndSamplers)
    {
      const auto& tcoordname = it.first;
      const auto& samplerBufferName = it.second;
      int tcoordComps =
        this->Arrays.find(samplerBufferName)->second.Arrays.front()->GetNumberOfComponents();
      std::string tCoordType;
      std::string suffix;
      if (tcoordComps == 1)
      {
        tCoordType = "float";
        suffix = ".x";
      }
      else
      {
        tCoordType = "vec2";
        suffix = ".st";
      }
      vsimpl += tCoordType + " " + tcoordname + " = texelFetchBuffer(" + samplerBufferName +
        ", pointId)" + suffix + ";\n";
    }
    if (info && info->Has(vtkProp::GENERAL_TEXTURE_TRANSFORM()))
    {
      vtkShaderProgram::Substitute(vsSource, "//VTK::TCoord::Dec",
        "//VTK::TCoord::Dec\n"
        "uniform mat4 tcMatrix;",
        false);
      for (const auto& it : tcoordAndSamplers)
      {
        const auto& tcoordname = it.first;
        const auto& samplerBufferName = it.second;
        int tcoordComps =
          this->Arrays.find(samplerBufferName)->second.Arrays.front()->GetNumberOfComponents();
        if (tcoordComps == 1)
        {
          vsimpl += "vec4 " + tcoordname + "Tmp = tcMatrix*vec4(" + tcoordname +
            ",0.0,0.0,1.0);\n" + tcoordname + "VCVSOutput = " + tcoordname + "Tmp.x/" + tcoordname +
            "Tmp.w;\n";
          if (this->SeamlessU)
          {
            vsimpl += tcoordname + "VCVSOutputU1 = fract(" + tcoordname + "VCVSOutput.x);\n" +
              tcoordname + "VCVSOutputU2 = fract(" + tcoordname + "VCVSOutput.x+0.5)-0.5;\n";
          }
        }
        else
        {
          vsimpl += "vec4 " + tcoordname + "Tmp = tcMatrix*vec4(" + tcoordname + ",0.0,1.0);\n" +
            tcoordname + "VCVSOutput = " + tcoordname + "Tmp.xy/" + tcoordname + "Tmp.w;\n";
          if (this->SeamlessU)
          {
            vsimpl += tcoordname + "VCVSOutputU1 = fract(" + tcoordname + "VCVSOutput.x);\n" +
              tcoordname + "VCVSOutputU2 = fract(" + tcoordname + "VCVSOutput.x+0.5)-0.5;\n";
          }
          if (this->SeamlessV)
          {
            vsimpl += tcoordname + "VCVSOutputV1 = fract(" + tcoordname + "VCVSOutput.y);\n" +
              tcoordname + "VCVSOutputV2 = fract(" + tcoordname + "VCVSOutput.y+0.5)-0.5;\n";
          }
        }
      }
    }
    else
    {
      for (const auto& it : tcoordAndSamplers)
      {
        const auto& tcoordname = it.first;
        vsimpl += tcoordname + "VCVSOutput = " + tcoordname + ";\n";
        if (this->SeamlessU)
        {
          vsimpl += tcoordname + "VCVSOutputU1 = fract(" + tcoordname + "VCVSOutput.x);\n" +
            tcoordname + "VCVSOutputU2 = fract(" + tcoordname + "VCVSOutput.x+0.5)-0.5;\n";
        }
        if (this->SeamlessV)
        {
          vsimpl += tcoordname + "VCVSOutputV1 = fract(" + tcoordname + "VCVSOutput.y);\n" +
            tcoordname + "VCVSOutputV2 = fract(" + tcoordname + "VCVSOutput.y+0.5)-0.5;\n";
        }
      }
    }

    vtkShaderProgram::Substitute(vsSource, "//VTK::TCoord::Impl", vsimpl);

    // now create the rest of the vertex and geometry shader code
    std::string vsdec;
    std::string fsdec;
    for (const auto& it : tcoordAndSamplers)
    {
      const auto& tcoordname = it.first;
      const auto& samplerBufferName = it.second;
      int tcoordComps =
        this->Arrays.find(samplerBufferName)->second.Arrays.front()->GetNumberOfComponents();
      std::string tCoordType;
      if (tcoordComps == 1)
      {
        tCoordType = "float";
      }
      else
      {
        tCoordType = "vec2";
      }
      vsdec += "uniform highp samplerBuffer " + samplerBufferName + ";\n";
      vsdec += "out " + tCoordType + " " + tcoordname + "VCVSOutput;\n";
      if (this->SeamlessU)
      {
        vsdec += "out float " + tcoordname + "VCVSOutputU1;\n";
        vsdec += "out float " + tcoordname + "VCVSOutputU2;\n";
      }
      if (this->SeamlessV && tcoordComps > 1)
      {
        vsdec += "out float " + tcoordname + "VCVSOutputV1;\n";
        vsdec += "out float " + tcoordname + "VCVSOutputV2;\n";
      }
      fsdec += "in " + tCoordType + " " + tcoordname + "VCVSOutput;\n";
      if (this->SeamlessU)
      {
        fsdec += "in float " + tcoordname + "VCVSOutputU1;\n";
        fsdec += "in float " + tcoordname + "VCVSOutputU2;\n";
      }
      if (this->SeamlessV && tcoordComps > 1)
      {
        fsdec += "in float " + tcoordname + "VCVSOutputV1;\n";
        fsdec += "in float " + tcoordname + "VCVSOutputV2;\n";
      }
    }

    vtkShaderProgram::Substitute(vsSource, "//VTK::TCoord::Dec", vsdec);
    vtkShaderProgram::Substitute(fsSource, "//VTK::TCoord::Dec", fsdec);

    int nbTex2d = 0;

    // OK now handle the fragment shader implementation
    // everything else has been done.
    std::string tCoordImpFS;
    for (size_t i = 0; i < textures.size(); ++i)
    {
      vtkTexture* texture = textures[i].first;

      // ignore cubemaps
      if (texture->GetCubeMap())
      {
        continue;
      }

      // ignore special textures
      if (textures[i].second == "albedoTex" || textures[i].second == "normalTex" ||
        textures[i].second == "materialTex" || textures[i].second == "brdfTex" ||
        textures[i].second == "emissiveTex" || textures[i].second == "anisotropyTex" ||
        textures[i].second == "coatNormalTex" || textures[i].second == "specularTex" ||
        textures[i].second == "specularColorTex" || textures[i].second == "colortexture")
      {
        continue;
      }

      nbTex2d++;

      std::stringstream ss;

      // do we have special tcoords for this texture?
      auto tcoordAndSampler =
        this->GetTextureCoordinateAndSamplerBufferNames(textures[i].second.c_str());
      const auto& tcoordname = tcoordAndSampler.first;
      const auto& samplerBufferName = tcoordAndSampler.second;
      int tcoordComps =
        this->Arrays.find(samplerBufferName)->second.Arrays.front()->GetNumberOfComponents();

      std::string tCoordImpFSPre;
      std::string tCoordImpFSPost;
      if (tcoordComps == 1)
      {
        tCoordImpFSPre = "vec2(";
        tCoordImpFSPost = ", 0.0)";
      }
      else
      {
        tCoordImpFSPre = "";
        tCoordImpFSPost = "";
      }

      // Read texture color
      if (this->SeamlessU || (this->SeamlessV && tcoordComps > 1))
      {
        // Implementation of "Cylindrical and Toroidal Parameterizations Without Vertex Seams"
        // Marco Turini, 2011
        if (tcoordComps == 1)
        {
          ss << "  float texCoord;\n";
        }
        else
        {
          ss << "  vec2 texCoord;\n";
        }
        if (this->SeamlessU)
        {
          ss << "  if (fwidth(" << tCoordImpFSPre << tcoordname << "VCVSOutputU1" << tCoordImpFSPost
             << ") <= fwidth(" << tCoordImpFSPre << tcoordname << "VCVSOutputU2" << tCoordImpFSPost
             << "))\n  {\n"
             << "    texCoord.x = " << tCoordImpFSPre << tcoordname << "VCVSOutputU1"
             << tCoordImpFSPost << ";\n  }\n  else\n  {\n"
             << "    texCoord.x = " << tCoordImpFSPre << tcoordname << "VCVSOutputU2"
             << tCoordImpFSPost << ";\n  }\n";
        }
        else
        {
          ss << "  texCoord.x = " << tCoordImpFSPre << tcoordname << "VCVSOutput" << tCoordImpFSPost
             << ".x"
             << ";\n";
        }
        if (tcoordComps > 1)
        {
          if (this->SeamlessV)
          {
            ss << "  if (fwidth(" << tCoordImpFSPre << tcoordname << "VCVSOutputV1"
               << tCoordImpFSPost << ") <= fwidth(" << tCoordImpFSPre << tcoordname
               << "VCVSOutputV2" << tCoordImpFSPost << "))\n  {\n"
               << "    texCoord.y = " << tCoordImpFSPre << tcoordname << "VCVSOutputV1"
               << tCoordImpFSPost << ";\n  }\n  else\n  {\n"
               << "    texCoord.y = " << tCoordImpFSPre << tcoordname << "VCVSOutputV2"
               << tCoordImpFSPost << ";\n  }\n";
          }
          else
          {
            ss << "  texCoord.y = " << tCoordImpFSPre << tcoordname << "VCVSOutput"
               << tCoordImpFSPost << ".y"
               << ";\n";
          }
        }
        ss << "  vec4 tcolor_" << i << " = texture(" << textures[i].second
           << ", texCoord); // Read texture color\n";
      }
      else
      {
        ss << "vec4 tcolor_" << i << " = texture(" << textures[i].second << ", " << tCoordImpFSPre
           << tcoordname << "VCVSOutput" << tCoordImpFSPost << "); // Read texture color\n";
      }

      vtkTextureObject* textureObject = vtkOpenGLTexture::SafeDownCast(texture)->GetTextureObject();
      if (!textureObject)
      {
        vtkErrorMacro("Could not find the vtkTextureObject");
        return;
      }

      // Update color based on texture number of components
      int tNumComp = textureObject->GetComponents();
      switch (tNumComp)
      {
        case 1:
          ss << "tcolor_" << i << " = vec4(tcolor_" << i << ".r,tcolor_" << i << ".r,tcolor_" << i
             << ".r,1.0)";
          break;
        case 2:
          ss << "tcolor_" << i << " = vec4(tcolor_" << i << ".r,tcolor_" << i << ".r,tcolor_" << i
             << ".r,tcolor_" << i << ".g)";
          break;
        case 3:
          ss << "tcolor_" << i << " = vec4(tcolor_" << i << ".r,tcolor_" << i << ".g,tcolor_" << i
             << ".b,1.0)";
      }
      ss << "; // Update color based on texture nbr of components \n";

      // Define final color based on texture blending
      if (nbTex2d == 1)
      {
        ss << "vec4 tcolor = tcolor_" << i << "; // BLENDING: None (first texture) \n\n";
      }
      else
      {
        int tBlending = vtkOpenGLTexture::SafeDownCast(texture)->GetBlendingMode();
        switch (tBlending)
        {
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_REPLACE:
            ss << "tcolor.rgb = tcolor_" << i << ".rgb * tcolor_" << i << ".a + "
               << "tcolor.rgb * (1 - tcolor_" << i << " .a); // BLENDING: Replace\n"
               << "tcolor.a = tcolor_" << i << ".a + tcolor.a * (1 - tcolor_" << i
               << " .a); // BLENDING: Replace\n\n";
            break;
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_MODULATE:
            ss << "tcolor *= tcolor_" << i << "; // BLENDING: Modulate\n\n";
            break;
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_ADD:
            ss << "tcolor.rgb = tcolor_" << i << ".rgb * tcolor_" << i << ".a + "
               << "tcolor.rgb * tcolor.a; // BLENDING: Add\n"
               << "tcolor.a += tcolor_" << i << ".a; // BLENDING: Add\n\n";
            break;
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_ADD_SIGNED:
            ss << "tcolor.rgb = tcolor_" << i << ".rgb * tcolor_" << i << ".a + "
               << "tcolor.rgb * tcolor.a - 0.5; // BLENDING: Add signed\n"
               << "tcolor.a += tcolor_" << i << ".a - 0.5; // BLENDING: Add signed\n\n";
            break;
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_INTERPOLATE:
            vtkDebugMacro(<< "Interpolate blending mode not supported for OpenGL2 backend.");
            break;
          case vtkTexture::VTK_TEXTURE_BLENDING_MODE_SUBTRACT:
            ss << "tcolor.rgb -= tcolor_" << i << ".rgb * tcolor_" << i
               << ".a; // BLENDING: Subtract\n\n";
            break;
          default:
            vtkDebugMacro(<< "No blending mode given, ignoring this texture colors.");
            ss << "// NO BLENDING MODE: ignoring this texture colors\n";
        }
      }
      tCoordImpFS += ss.str();
    }

    if (nbTex2d > 0)
    {
      vtkShaderProgram::Substitute(fsSource, "//VTK::TCoord::Impl",
        tCoordImpFS +
          "if (primitiveSize > 2) {\n"
          "  if (gl_FrontFacing == true || showTexturesOnBackface) {\n"
          "    gl_FragData[0] = gl_FragData[0] * tcolor;\n"
          "  }\n"
          "}\n");
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ReplaceShaderClip(
  vtkRenderer*, vtkActor*, std::string& vsSource, std::string& fsSource)
{
  if (this->GetNumberOfClippingPlanes())
  {
    // add all the clipping planes
    int numClipPlanes = this->GetNumberOfClippingPlanes();
    if (numClipPlanes > 6)
    {
      vtkErrorMacro(<< "This mapper can only use at most 6 clipping planes. "
                    << "You have specified " << numClipPlanes
                    << ". Please reduce the number of clipping planes.");
    }

    // clip planes
    vtkShaderProgram::Substitute(vsSource, "//VTK::Clip::Dec",
      "uniform highp int numClipPlanes;\n"
      "uniform vec4 clipPlanes[6];\n"
      "out float clipDistancesVSOutput[6];");
    vtkShaderProgram::Substitute(vsSource, "//VTK::Clip::Impl",
      "for (int planeNum = 0; planeNum < numClipPlanes; planeNum++)\n"
      "{\n"
      "  clipDistancesVSOutput[planeNum] = dot(clipPlanes[planeNum], vertexMC);\n"
      "}\n");
    vtkShaderProgram::Substitute(fsSource, "//VTK::Clip::Dec",
      "uniform highp int numClipPlanes;\n"
      "in float clipDistancesVSOutput[6];");
    vtkShaderProgram::Substitute(fsSource, "//VTK::Clip::Impl",
      "for (int planeNum = 0; planeNum < numClipPlanes; planeNum++)\n"
      "{\n"
      "  if (clipDistancesVSOutput[planeNum] < 0.0) discard;\n"
      "}\n");
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdateUniformLocations()
{
  vtkShaderProgram* program = this->ShaderProgram;
  if (auto cachedProgram = this->CachedLocProgram.Lock())
  {
    if (cachedProgram == program && this->CachedLocLinkCount == program->GetLinkCount())
    {
      return;
    }
  }
  auto& loc = this->UniformLocs;
  // SetShaderParameters uniforms
  loc.ViewportDimensions = program->FindUniform("viewportDimensions");
  loc.LineWidth = program->FindUniform("lineWidth");
  loc.RenderPointsAsSpheres = program->FindUniform("renderPointsAsSpheres");
  loc.RenderLinesAsTubes = program->FindUniform("renderLinesAsTubes");
  loc.PointPicking = program->FindUniform("pointPicking");
  loc.VertexColor = program->FindUniform("vertex_color");
  loc.EdgeColor = program->FindUniform("edgeColor");
  loc.EdgeOpacity = program->FindUniform("edgeOpacity");
  loc.EdgeVisibility = program->FindUniform("edgeVisibility");
  loc.Wireframe = program->FindUniform("wireframe");
  loc.EdgeWidth = program->FindUniform("edgeWidth");
  loc.CameraParallel = program->FindUniform("cameraParallel");
  loc.ZCalcR = program->FindUniform("ZCalcR");
  loc.ZCalcS = program->FindUniform("ZCalcS");
  loc.NumClipPlanes = program->FindUniform("numClipPlanes");
  loc.ClipPlanes = program->FindUniform("clipPlanes");
  loc.MapperIndex = program->FindUniform("mapperIndex");
  // cell-type agent uniforms
  loc.CellType = program->FindUniform("cellType");
  loc.EnableLights = program->FindUniform("enable_lights");
  loc.VertexPass = program->FindUniform("vertex_pass");
  loc.PrimitiveSize = program->FindUniform("primitiveSize");
  loc.PointCount = program->FindUniform("pointCount");
  loc.PointSize = program->FindUniform("pointSize");
  loc.CellIdOffset = program->FindUniform("cellIdOffset");
  loc.VertexIdOffset = program->FindUniform("vertexIdOffset");
  loc.EdgeValueBufferOffset = program->FindUniform("edgeValueBufferOffset");
  loc.PointIdOffset = program->FindUniform("pointIdOffset");
  loc.PrimitiveIdOffset = program->FindUniform("primitiveIdOffset");
  loc.UsesCellMap = program->FindUniform("usesCellMap");
  loc.UsesEdgeValues = program->FindUniform("usesEdgeValues");
  loc.UseIndexedPointId = program->FindUniform("useIndexedPointId");
  this->CachedLocProgram.Reset(program);
  this->CachedLocLinkCount = program->GetLinkCount();
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::SetShaderParameters(vtkRenderer* renderer, vtkActor* actor)
{
  if (!this->ShaderProgram)
  {
    return;
  }
  // Resolve (once per program link) the locations of every uniform set on the
  // per-draw hot path, so the agents and the code below can set them by location
  // instead of repeating name->location lookups.
  this->UpdateUniformLocations();
  // set uniform values
  int vp[4] = {};
  auto renWin = vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());
  vtkOpenGLState* ostate = renWin->GetState();
  ostate->vtkglGetIntegerv(GL_VIEWPORT, vp);
  float vpDims[4];
  for (int i = 0; i < 4; ++i)
  {
    vpDims[i] = vp[i];
  }
  const float lineWidth = actor->GetProperty()->GetLineWidth();
  const float edgeWidth = actor->GetProperty()->GetEdgeWidth();

  vtkPolyData* mesh = this->CurrentInput;
  vtkIdType numPoints = 0;

  if (mesh)
  {
    numPoints = mesh->GetNumberOfPoints();

#ifdef VTK_USE_64BIT_IDS
    if (numPoints > std::numeric_limits<int>::max())
    {
      vtkWarningMacro(<< "Input mesh has " << numPoints
                      << " points, which exceeds the maximum supported by OpenGL. "
                      << "Point count will be truncated.");
    }
#endif
  }
  else
  {
    vtkWarningMacro(<< "No input mesh for mapper, point count will be set to 0.");
  }

  const auto& loc = this->UniformLocs;
  this->ShaderProgram->SetUniform4f(loc.ViewportDimensions, vpDims);
  this->ShaderProgram->SetUniformf(loc.LineWidth, lineWidth);
  this->ShaderProgram->SetUniformi(
    loc.RenderPointsAsSpheres, actor->GetProperty()->GetRenderPointsAsSpheres() ? 1 : 0);
  this->ShaderProgram->SetUniformi(
    loc.RenderLinesAsTubes, actor->GetProperty()->GetRenderLinesAsTubes() ? 1 : 0);
  this->ShaderProgram->SetUniformi(loc.PointPicking, this->PointPicking ? 1 : 0);
  this->ShaderProgram->SetUniform3f(loc.VertexColor, actor->GetProperty()->GetVertexColor());
  this->ShaderProgram->SetUniform3f(loc.EdgeColor, actor->GetProperty()->GetEdgeColor());
  this->ShaderProgram->SetUniformf(loc.EdgeOpacity, actor->GetProperty()->GetEdgeOpacity());
  this->ShaderProgram->SetUniformi(loc.EdgeVisibility, actor->GetProperty()->GetEdgeVisibility());
  this->ShaderProgram->SetUniformi(loc.PointCount, static_cast<int>(numPoints));
  this->ShaderProgram->SetUniformi(
    loc.Wireframe, actor->GetProperty()->GetRepresentation() == VTK_WIREFRAME);
  // Always drive edge overlay thickness from screen-space lineWidth and clamp it
  // to a modest range to avoid saturating entire faces due to numerical differences
  // across backends (WebGL vs desktop). The tube look will be layered by color; we
  // do not need very large overlay widths here.
  if (actor->GetProperty()->GetUseLineWidthForEdgeThickness())
  {
    this->ShaderProgram->SetUniformf(loc.EdgeWidth, lineWidth);
  }
  else
  {
    this->ShaderProgram->SetUniformf(loc.EdgeWidth, edgeWidth);
  }

  vtkOpenGLCamera* oglCam = vtkOpenGLCamera::SafeDownCast(renderer->GetActiveCamera());
  if (oglCam)
  {
    vtkMatrix4x4* wcdc = nullptr;
    vtkMatrix4x4* wcvc = nullptr;
    vtkMatrix3x3* norms = nullptr;
    vtkMatrix4x4* vcdc = nullptr;
    oglCam->GetKeyMatrices(renderer, wcvc, norms, vcdc, wcdc);
    this->ShaderProgram->SetUniformi(loc.CameraParallel, oglCam->GetParallelProjection());
    if (loc.ZCalcR != -1)
    {
      const float zCalcS = oglCam->GetParallelProjection()
        ? static_cast<float>(vcdc->GetElement(2, 2))
        : static_cast<float>(-0.5 * vcdc->GetElement(2, 2) + 0.5);
      this->ShaderProgram->SetUniformf(loc.ZCalcS, zCalcS);
      const double denom = static_cast<double>(renderer->GetSize()[0]) * vcdc->GetElement(0, 0);
      if (denom != 0.0)
      {
        const float radius = actor->GetProperty()->GetRenderPointsAsSpheres()
          ? actor->GetProperty()->GetPointSize()
          : actor->GetProperty()->GetLineWidth();
        this->ShaderProgram->SetUniformf(loc.ZCalcR, radius / static_cast<float>(denom));
      }
      else
      {
        this->ShaderProgram->SetUniformf(loc.ZCalcR, 0.0f);
      }
    }
  }

  if (this->GetNumberOfClippingPlanes() && loc.NumClipPlanes != -1 && loc.ClipPlanes != -1)
  {
    // add all the clipping planes
    int numClipPlanes = this->GetNumberOfClippingPlanes();
    if (numClipPlanes > 6)
    {
      vtkErrorMacro(<< "This mapper can only use at most 6 clipping planes. "
                    << "You have specified " << numClipPlanes
                    << ". Please reduce the number of clipping planes.");
      numClipPlanes = 6;
    }

    double shift[3] = { 0.0, 0.0, 0.0 };
    double scale[3] = { 1.0, 1.0, 1.0 };
    if (this->GetCoordShiftAndScaleEnabled())
    {
      std::copy(this->ShiftValues.begin(), this->ShiftValues.end(), shift);
      std::copy(this->ScaleValues.begin(), this->ScaleValues.end(), scale);
    }

    float planeEquations[6][4];
    for (int i = 0; i < numClipPlanes; i++)
    {
      double planeEquation[4];
      actor->GetModelToWorldMatrix(this->TempMatrix4);
      this->GetClippingPlaneInDataCoords(this->TempMatrix4, i, planeEquation);

      // multiply by shift scale if set
      planeEquations[i][0] = planeEquation[0] / scale[0];
      planeEquations[i][1] = planeEquation[1] / scale[1];
      planeEquations[i][2] = planeEquation[2] / scale[2];
      planeEquations[i][3] = planeEquation[3] + planeEquation[0] * shift[0] +
        planeEquation[1] * shift[1] + planeEquation[2] * shift[2];
    }
    this->ShaderProgram->SetUniformi(loc.NumClipPlanes, numClipPlanes);
    this->ShaderProgram->SetUniform4fv(
      loc.ClipPlanes, 6, reinterpret_cast<const float*>(planeEquations));
  }
  vtkOpenGLCheckErrorMacro("failed after UpdateShader");

  vtkHardwareSelector* selector = renderer->GetSelector();
  if (selector && loc.MapperIndex != -1)
  {
    this->ShaderProgram->SetUniform3f(loc.MapperIndex, selector->GetPropColorValue());
  }

  // textures
  if (this->HaveTextures(actor))
  {
    this->ShaderProgram->SetUniformi(
      "showTexturesOnBackface", actor->GetProperty()->GetShowTexturesOnBackface() ? 1 : 0);

    std::vector<TextureInfo> textures = this->GetTextures(actor);
    for (size_t i = 0; i < textures.size(); ++i)
    {
      vtkTexture* texture = textures[i].first;
      if (texture && this->ShaderProgram->IsUniformUsed(textures[i].second.c_str()))
      {
        int tunit = vtkOpenGLTexture::SafeDownCast(texture)->GetTextureUnit();
        this->ShaderProgram->SetUniformi(textures[i].second.c_str(), tunit);
      }
    }

    // check for tcoord transform matrix
    vtkInformation* info = actor->GetPropertyKeys();
    vtkOpenGLCheckErrorMacro("failed after Render");
    if (info && info->Has(vtkProp::GENERAL_TEXTURE_TRANSFORM()) &&
      this->ShaderProgram->IsUniformUsed("tcMatrix"))
    {
      double* dmatrix = info->Get(vtkProp::GENERAL_TEXTURE_TRANSFORM());
      float fmatrix[16];
      for (int i = 0; i < 4; i++)
      {
        for (int j = 0; j < 4; j++)
        {
          fmatrix[j * 4 + i] = dmatrix[i * 4 + j];
        }
      }
      this->ShaderProgram->SetUniformMatrix4x4("tcMatrix", fmatrix);
      vtkOpenGLCheckErrorMacro("failed after Render");
    }
  }
  // allow the program to set what it wants
  this->InvokeEvent(vtkCommand::UpdateShaderEvent, this->ShaderProgram);
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::GetCoordShiftAndScaleEnabled()
{
  auto value = vtkOpenGLVertexBufferObject::GetGlobalCoordShiftAndScaleEnabled()
    ? this->CoordinateShiftAndScaleInUse
    : false;
  vtkDebugMacro(<< this->GetClassName() << " (" << this
                << "): returning CoordShiftAndScaleEnabled of " << value);
  return value;
}

//------------------------------------------------------------------------------
int vtkOpenGLLowMemoryPolyDataMapper::GetCoordShiftAndScaleMethod()
{
  auto value = vtkOpenGLVertexBufferObject::GetGlobalCoordShiftAndScaleEnabled()
    ? this->ShiftScaleMethod
    : ShiftScaleMethodType::DISABLE_SHIFT_SCALE;
  vtkDebugMacro(<< this->GetClassName() << " (" << this
                << "): returning CoordShiftAndScaleMethod of " << static_cast<int>(value));
  return value;
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ComputeShiftScaleTransform(vtkRenderer*, vtkActor*)
{
  if (this->CoordinateShiftAndScaleInUse)
  {
    this->SSInverseTransform->Identity();
    this->SSInverseTransform->Translate(
      this->ShiftValues[0], this->ShiftValues[1], this->ShiftValues[2]);
    this->SSInverseTransform->Scale(
      1.0 / this->ScaleValues[0], 1.0 / this->ScaleValues[1], 1.0 / this->ScaleValues[2]);
    this->SSInverseTransform->GetTranspose(this->SSMatrix);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdateShiftScale(vtkRenderer* renderer, vtkActor* actor)
{
  this->ComputeShiftScale(renderer, actor, this->CurrentInput->GetPoints()->GetData());
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ComputeShiftScale(
  vtkRenderer* renderer, vtkActor* actor, vtkDataArray* array)
{
  if (array->GetNumberOfComponents() != 3)
  {
    vtkWarningMacro(<< "Shift scale cannot be computed for " << array->GetObjectDescription()
                    << " because it does not have 3 components.");
    return;
  }

  // first consider auto
  bool useSS = false;
  if (this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::AUTO_SHIFT_SCALE)
  {
    // first compute the diagonal size and distance from origin for this data
    // we use squared values to avoid sqrt calls
    double diag2 = 0.0;
    double dist2 = 0.0;
    for (int i = 0; i < 3; ++i)
    {
      double range[2];
      array->GetRange(range, i);
      double delta = range[1] - range[0];
      diag2 += (delta * delta);
      double dshift = 0.5 * (range[1] + range[0]);
      dist2 += (dshift * dshift);
    }
    // if the data is far from the origin relative to it's size
    // or if the size itself is huge when not far from the origin
    // or if it is a point, but far from the origin
    if ((diag2 > 0 && (fabs(dist2) / diag2 > 1.0e6 || fabs(log10(diag2)) > 3.0)) ||
      (diag2 == 0 && dist2 > 1.0e6))
    {
      useSS = true;
    }
    else if (this->CoordinateShiftAndScaleInUse)
    {
      // make sure to reset if we go far away and come back.
      this->CoordinateShiftAndScaleInUse = false;
      this->ShiftValues.fill(0);
      this->ScaleValues.fill(1);
      return;
    }
  }

  if (useSS || this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::ALWAYS_AUTO_SHIFT_SCALE)
  {
    std::array<double, 3> shift;
    std::array<double, 3> scale;
    for (int i = 0; i < 3; ++i)
    {
      double range[2];
      array->GetRange(range, i);
      shift[i] = (0.5 * (range[1] + range[0]));
      double delta = range[1] - range[0];
      if (delta > 0)
      {
        scale[i] = (1.0 / delta);
      }
      else
      {
        scale[i] = (1.0);
      }
    }
    this->SetShiftValues(shift[0], shift[1], shift[2]);
    this->SetScaleValues(scale[0], scale[1], scale[2]);
    return;
  }

  if (this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::AUTO_SHIFT)
  {
    std::array<double, 3> shift;
    for (int i = 0; i < 3; ++i)
    {
      double range[2];
      array->GetRange(range, i);
      shift[i] = (0.5 * (range[1] + range[0]));
    }
    this->SetScaleValues(1.0, 1.0, 1.0);
    this->SetShiftValues(shift[0], shift[1], shift[2]);
    return;
  }

  auto camera = renderer->GetActiveCamera();
  if (camera && actor &&
    (this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::NEAR_PLANE_SHIFT_SCALE ||
      this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE))
  {
    vtkCamera* cam = camera;
    double amatrix[16];
    actor->GetMatrix(amatrix);

    double* ishift = cam->GetNearPlaneShift();
    double iscale = cam->GetNearPlaneScale();
    if (this->GetCoordShiftAndScaleMethod() == ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE)
    {
      ishift = cam->GetFocalPointShift();
      iscale = cam->GetFocalPointScale();
    }

    // push camera values through inverse actor matrix
    double imatrix[16];
    vtkMatrix4x4::Invert(amatrix, imatrix);

    double tmp[4];
    tmp[0] = ishift[0];
    tmp[1] = ishift[1];
    tmp[2] = ishift[2];
    tmp[3] = 1;
    vtkMatrix4x4::MultiplyPoint(imatrix, tmp, tmp);
    this->SetShiftValues(tmp[0] / tmp[3], tmp[1] / tmp[3], tmp[2] / tmp[3]);

    tmp[0] = iscale;
    tmp[1] = iscale;
    tmp[2] = iscale;
    tmp[3] = 1;
    vtkMatrix4x4::MultiplyPoint(imatrix, tmp, tmp);
    this->SetScaleValues(tmp[0] ? tmp[3] / tmp[0] : 1.0, tmp[1] ? tmp[3] / tmp[1] : 1.0,
      tmp[2] ? tmp[3] / tmp[2] : 1.0);
    return;
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::SetShiftValues(double x, double y, double z)
{
  if (x == this->ShiftValues[0] && y == this->ShiftValues[1] && z == this->ShiftValues[2])
  {
    return;
  }

  this->ShiftScaleTimeStamp.Modified();
  this->CoordinateShiftAndScaleInUse = false;
  this->ShiftValues[0] = x;
  this->ShiftValues[1] = y;
  this->ShiftValues[2] = z;
  for (std::size_t i = 0; i < 3; ++i)
  {
    if (this->ShiftValues.at(i) != 0.0)
    {
      this->CoordinateShiftAndScaleInUse = true;
      return;
    }
  }
  for (unsigned int i = 0; i < this->ScaleValues.size(); ++i)
  {
    if (this->ScaleValues.at(i) != 1.0)
    {
      this->CoordinateShiftAndScaleInUse = true;
      return;
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::SetScaleValues(double x, double y, double z)
{
  if (x == this->ScaleValues[0] && y == this->ScaleValues[1] && z == this->ScaleValues[2])
  {
    return;
  }

  this->ShiftScaleTimeStamp.Modified();
  this->CoordinateShiftAndScaleInUse = false;
  this->ScaleValues[0] = x;
  this->ScaleValues[1] = y;
  this->ScaleValues[2] = z;
  for (std::size_t i = 0; i < 3; ++i)
  {
    if (this->ShiftValues.at(i) != 0.0)
    {
      this->CoordinateShiftAndScaleInUse = true;
      return;
    }
  }
  for (unsigned int i = 0; i < this->ScaleValues.size(); ++i)
  {
    if (this->ScaleValues.at(i) != 1.0)
    {
      this->CoordinateShiftAndScaleInUse = true;
      return;
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ComputeCameraBasedShiftScale(
  vtkRenderer* renderer, vtkActor* actor, vtkPolyData* mesh)
{
  if (this->PauseShiftScale)
  {
    return;
  }
  // only when shift scale method is one of these two.
  switch (this->ShiftScaleMethod)
  {
    case ShiftScaleMethodType::NEAR_PLANE_SHIFT_SCALE:
    case ShiftScaleMethodType::FOCAL_POINT_SHIFT_SCALE:
    {
      using namespace vtk::literals;
      auto positionsIt = this->Arrays.find("positions"_token);
      if (positionsIt != this->Arrays.end())
      {
        this->ComputeShiftScale(renderer, actor, mesh->GetPoints()->GetData());
      }
      break;
    }
    default:
      break;
  }
}

//------------------------------------------------------------------------------
vtkOpenGLLowMemoryPolyDataMapper::ShaderColorSourceAttribute
vtkOpenGLLowMemoryPolyDataMapper::DetermineShaderColorSource(vtkPolyData* mesh)
{
  auto colors = this->GetColors(mesh);
  // The shader only gets a `colors` sampler when BindArraysToTextureBuffers was able to upload
  // one color per point or per cell; InstallArrayTextureShaderDeclarations declares it under the
  // very same condition. Field data coloring maps a single tuple for the whole mesh, so picking a
  // per-point or per-cell color source for it would emit a shader that samples an undeclared
  // `colors` and fail to compile. Keep the two conditions in lockstep.
  const bool colorsAreBindable = colors != nullptr &&
    (colors->GetNumberOfTuples() == mesh->GetNumberOfPoints() ||
      colors->GetNumberOfTuples() == mesh->GetNumberOfCells());
  // Determine where the colors come from.
  auto result = ShaderColorSourceAttribute::Uniform;
  if (this->ScalarVisibility)
  {
    if (colorsAreBindable)
    {
      result = ShaderColorSourceAttribute::Point;
    }
    // We must figure out how the scalars should be mapped to the polydata.
    if ((this->ScalarMode == VTK_SCALAR_MODE_USE_CELL_DATA ||
          this->ScalarMode == VTK_SCALAR_MODE_USE_CELL_FIELD_DATA ||
          this->ScalarMode == VTK_SCALAR_MODE_USE_FIELD_DATA ||
          !mesh->GetPointData()->GetScalars()) &&
      this->ScalarMode != VTK_SCALAR_MODE_USE_POINT_FIELD_DATA && colorsAreBindable &&
      colors->GetNumberOfTuples() > 0)
    {
      result = ShaderColorSourceAttribute::Cell;
    }
  }
  if (this->InterpolateScalarsBeforeMapping && this->ColorCoordinates)
  {
    result = ShaderColorSourceAttribute::PointTexture;
  }
  return result;
}

//------------------------------------------------------------------------------
vtkOpenGLLowMemoryPolyDataMapper::ShaderNormalSourceAttribute
vtkOpenGLLowMemoryPolyDataMapper::DetermineShaderNormalSource(vtkActor* actor, vtkPolyData* mesh)
{
  // Determine where the normals come from.
  auto result = ShaderNormalSourceAttribute::Primitive;
  if (actor->GetProperty()->GetInterpolation() != VTK_FLAT)
  {
    if (this->GetPointNormals(mesh))
    {
      result = ShaderNormalSourceAttribute::Point;
    }
  }
  // if we have cell normals, use those.
  if (result == ShaderNormalSourceAttribute::Primitive && this->GetCellNormals(mesh) != nullptr)
  {
    result = ShaderNormalSourceAttribute::Cell;
  }
  return result;
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetColors(vtkPolyData* mesh)
{
  int cellFlag; // not used
  this->MapScalars(mesh, 1.0, cellFlag);
  return this->Colors;
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetPointNormals(vtkPolyData* mesh)
{
  return mesh->GetPointData()->GetNormals();
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetPointTangents(vtkPolyData* mesh)
{
  return mesh->GetPointData()->GetTangents();
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetTextureCoordinates(vtkPolyData* mesh)
{
  return mesh->GetPointData()->GetTCoords();
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetColorTextureCoordinates(vtkPolyData*)
{
  vtkDataArray* colorTCoords = nullptr;
  if (this->InterpolateScalarsBeforeMapping && this->ColorCoordinates)
  {
    colorTCoords = this->ColorCoordinates;
  }
  return colorTCoords;
}

//------------------------------------------------------------------------------
vtkDataArray* vtkOpenGLLowMemoryPolyDataMapper::GetCellNormals(vtkPolyData* mesh)
{
  return mesh->GetCellData()->GetNormals();
}

//------------------------------------------------------------------------------
bool vtkOpenGLLowMemoryPolyDataMapper::HaveTextures(vtkActor* actor)
{
  return (this->GetNumberOfTextures(actor) > 0);
}

//------------------------------------------------------------------------------
unsigned int vtkOpenGLLowMemoryPolyDataMapper::GetNumberOfTextures(vtkActor* actor)
{
  return static_cast<unsigned int>(this->GetTextures(actor).size());
}

//------------------------------------------------------------------------------
std::vector<vtkOpenGLLowMemoryPolyDataMapper::TextureInfo>
vtkOpenGLLowMemoryPolyDataMapper::GetTextures(vtkActor* actor)
{
  std::vector<TextureInfo> result;
  if (this->ColorTextureMap)
  {
    result.emplace_back(this->InternalColorTexture, "colortexture");
  }
  if (actor->GetTexture())
  {
    result.emplace_back(actor->GetTexture(), "actortexture");
  }
  auto textures = actor->GetProperty()->GetAllTextures();
  for (const auto& ti : textures)
  {
    result.emplace_back(ti.second, ti.first);
  }
  return result;
}

//------------------------------------------------------------------------------
std::pair<std::string, std::string>
vtkOpenGLLowMemoryPolyDataMapper::GetTextureCoordinateAndSamplerBufferNames(const char* tname)
{
  for (const auto& it : this->ExtraAttributes)
  {
    if (it.second.TextureName == tname && it.second.DataArrayNames.size() == 1)
    {
      return { it.first, it.second.DataArrayNames[0] };
    }
  }

  // Return the attribute name of the specific tcoords used for scalar coloring with texture
  if (tname == std::string("colortexture"))
  {
    return { "colorTCoord", "colorTCoords" };
  }

  return { "tcoord", "tcoords" };
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdatePBRStateCache(vtkRenderer*, vtkActor* actor)
{
  bool hasAnisotropy = actor->GetProperty()->GetInterpolation() == VTK_PBR &&
    actor->GetProperty()->GetAnisotropy() != 0.0;
  bool hasClearCoat = actor->GetProperty()->GetInterpolation() == VTK_PBR &&
    actor->GetProperty()->GetCoatStrength() > 0.0;

  std::vector<TextureInfo> textures = this->GetTextures(actor);
  bool usesNormalMap = std::find_if(textures.begin(), textures.end(), [](const TextureInfo& tex)
                         { return tex.second == "normalTex"; }) != textures.end();
  bool usesCoatNormalMap = this->HasClearCoat &&
    std::find_if(textures.begin(), textures.end(),
      [](const TextureInfo& tex) { return tex.second == "coatNormalTex"; }) != textures.end();
  bool usesRotationMap = std::find_if(textures.begin(), textures.end(), [](const TextureInfo& tex)
                           { return tex.second == "anisotropyTex"; }) != textures.end();

  if (hasAnisotropy != this->HasAnisotropy)
  {
    this->HasAnisotropy = hasAnisotropy;
    this->PBRStateTimeStamp.Modified();
  }
  if (hasClearCoat != this->HasClearCoat)
  {
    this->HasClearCoat = hasClearCoat;
    this->PBRStateTimeStamp.Modified();
  }
  if (usesNormalMap != this->UsesNormalMap)
  {
    this->UsesNormalMap = usesNormalMap;
    this->PBRStateTimeStamp.Modified();
  }
  if (usesCoatNormalMap != this->UsesCoatNormalMap)
  {
    this->UsesCoatNormalMap = usesCoatNormalMap;
    this->PBRStateTimeStamp.Modified();
  }
  if (usesRotationMap != this->UsesRotationMap)
  {
    this->UsesRotationMap = usesRotationMap;
    this->PBRStateTimeStamp.Modified();
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdateGLSLMods(vtkRenderer*, vtkActor*)
{
  for (vtkObject* obj : *(this->GLSLMods))
  {
    if (auto cameraMod = vtkGLSLModCamera::SafeDownCast(obj))
    {
      // camera mod needs additional information before they can set shader parameters.
      if (this->CoordinateShiftAndScaleInUse)
      {
        cameraMod->EnableShiftScale(this->CoordinateShiftAndScaleInUse, this->SSMatrix);
      }
      else
      {
        cameraMod->DisableShiftScale();
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::MapDataArrayToVertexAttribute(
  const char* vertexAttributeName, const char* dataArrayName, int fieldAssociation, int componentno)
{
  this->MapDataArray(vertexAttributeName, dataArrayName, "", fieldAssociation, componentno);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::MapDataArrayToMultiTextureAttribute(
  const char* tname, const char* dataArrayName, int fieldAssociation, int componentno)
{
  std::string coordname = tname;
  coordname += "_coord";
  this->MapDataArray(coordname.c_str(), dataArrayName, tname, fieldAssociation, componentno);
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::MapDataArray(const char* vertexAttributeName,
  const char* dataArrayName, const char* tname, int fieldAssociation, int componentno)
{
  if (!vertexAttributeName)
  {
    return;
  }

  // store the mapping in the map
  if (!dataArrayName)
  {
    this->RemoveVertexAttributeMapping(vertexAttributeName);
    return;
  }

  vtkOpenGLLowMemoryPolyDataMapper::ExtraAttributeValue& aval =
    this->ExtraAttributes[vertexAttributeName];

  // Check for duplicates and only add the data array name if it is not already present.
  if (std::find(aval.DataArrayNames.begin(), aval.DataArrayNames.end(), dataArrayName) ==
    aval.DataArrayNames.end())
  {
    aval.DataArrayNames.emplace_back(dataArrayName);
  }

  // These fields are overwritten if the user calls this method multiple times for the same vertex
  // attribute name.
  aval.FieldAssociation = fieldAssociation;
  aval.ComponentNumber = componentno;
  aval.TextureName = tname;

  this->Modified();
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RemoveVertexAttributeMapping(const char* vertexAttributeName)
{
  auto itr = this->ExtraAttributes.find(vertexAttributeName);
  if (itr != this->ExtraAttributes.end())
  {
    this->UnbindArray(vtkStringToken(vertexAttributeName));
    this->ExtraAttributes.erase(itr);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::RemoveAllVertexAttributeMappings()
{
  for (auto itr = this->ExtraAttributes.begin(); itr != this->ExtraAttributes.end();
       itr = this->ExtraAttributes.begin())
  {
    this->RemoveVertexAttributeMapping(itr->first.c_str());
  }
}

namespace
{
struct ProcessFunctor
{
  template <typename TArray>
  void operator()(TArray* array, unsigned char* rawplowdata, unsigned char* rawphighdata,
    unsigned char* processdata, std::vector<unsigned int>& pixeloffsets)
  {
    auto arrayRange = vtk::DataArrayValueRange<1>(array);
    // get the buffer pointers we need
    for (auto pos : pixeloffsets)
    {
      unsigned int inval = 0;
      if (rawphighdata)
      {
        inval = rawphighdata[pos];
        inval = inval << 8;
      }
      inval |= rawplowdata[pos + 2];
      inval = inval << 8;
      inval |= rawplowdata[pos + 1];
      inval = inval << 8;
      inval |= rawplowdata[pos];
      const auto outval = static_cast<unsigned int>(arrayRange[inval]) + 1;
      processdata[pos] = outval & 0xff;
      processdata[pos + 1] = (outval & 0xff00) >> 8;
      processdata[pos + 2] = (outval & 0xff0000) >> 16;
    }
  }
};

struct CompositeFunctor
{
  template <typename TArray>
  void operator()(TArray* array, unsigned char* rawclowdata, unsigned char* rawchighdata,
    unsigned char* compositedata, std::vector<unsigned int>& pixeloffsets)
  {
    auto arrayRange = vtk::DataArrayValueRange<1>(array);
    for (auto pos : pixeloffsets)
    {
      unsigned int inval = 0;
      if (rawchighdata)
      {
        inval = rawchighdata[pos];
        inval = inval << 8;
      }
      inval |= rawclowdata[pos + 2];
      inval = inval << 8;
      inval |= rawclowdata[pos + 1];
      inval = inval << 8;
      inval |= rawclowdata[pos];
      vtkIdType cellId = inval;
      const auto outval = static_cast<unsigned int>(arrayRange[cellId]);
      compositedata[pos] = outval & 0xff;
      compositedata[pos + 1] = (outval & 0xff00) >> 8;
      compositedata[pos + 2] = (outval & 0xff0000) >> 16;
    }
  }
};
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::ProcessSelectorPixelBuffers(
  vtkHardwareSelector* sel, std::vector<unsigned int>& pixeloffsets, vtkProp*)
{
  vtkPolyData* mesh = this->CurrentInput;

  if (!this->PopulateSelectionSettings || !mesh)
  {
    return;
  }

  // which pass are we processing ?
  int currPass = sel->GetCurrentPass();

  // get some common useful values
  vtkPointData* pd = mesh->GetPointData();
  vtkCellData* cd = mesh->GetCellData();
  unsigned char* rawplowdata = sel->GetRawPixelBuffer(vtkHardwareSelector::POINT_ID_LOW24);
  unsigned char* rawphighdata = sel->GetRawPixelBuffer(vtkHardwareSelector::POINT_ID_HIGH24);

  // handle process pass
  if (currPass == vtkHardwareSelector::PROCESS_PASS)
  {
    vtkDataArray* processArray = nullptr;

    if (sel->GetUseProcessIdFromData())
    {
      processArray = this->ProcessIdArrayName ? pd->GetArray(this->ProcessIdArrayName) : nullptr;
    }

    // do we need to do anything to the process pass data?
    unsigned char* processdata = sel->GetRawPixelBuffer(vtkHardwareSelector::PROCESS_PASS);
    if (processdata && (processArray && processArray->GetDataType() == VTK_UNSIGNED_INT) &&
      rawplowdata)
    {
      using UIntArrays =
        vtkTypeList::Create<vtkAOSDataArrayTemplate<unsigned int>, vtkConstantArray<unsigned int>>;
      using Dispatcher = vtkArrayDispatch::DispatchByArray<UIntArrays>;
      ProcessFunctor functor;
      if (!Dispatcher::Execute(
            processArray, functor, rawplowdata, rawphighdata, processdata, pixeloffsets))
      {
        functor(processArray, rawplowdata, rawphighdata, processdata, pixeloffsets);
      }
    }
  }

  if (currPass == vtkHardwareSelector::POINT_ID_LOW24)
  {
    vtkAOSDataArrayTemplate<vtkIdType>* pointArrayId = this->PointIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(pd->GetArray(this->PointIdArrayName))
      : nullptr;

    // do we need to do anything to the point id data?
    if (rawplowdata && pointArrayId)
    {
      unsigned char* plowdata = sel->GetPixelBuffer(vtkHardwareSelector::POINT_ID_LOW24);

      for (auto pos : pixeloffsets)
      {
        unsigned int inval = 0;
        if (rawphighdata)
        {
          inval = rawphighdata[pos];
          inval = inval << 8;
        }
        inval |= rawplowdata[pos + 2];
        inval = inval << 8;
        inval |= rawplowdata[pos + 1];
        inval = inval << 8;
        inval |= rawplowdata[pos];
        vtkIdType outval = pointArrayId->GetValue(inval);
        plowdata[pos] = outval & 0xff;
        plowdata[pos + 1] = (outval & 0xff00) >> 8;
        plowdata[pos + 2] = (outval & 0xff0000) >> 16;
      }
    }
  }

  if (currPass == vtkHardwareSelector::POINT_ID_HIGH24)
  {
    vtkAOSDataArrayTemplate<vtkIdType>* pointArrayId = this->PointIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(pd->GetArray(this->PointIdArrayName))
      : nullptr;

    // do we need to do anything to the point id data?
    if (rawphighdata && pointArrayId)
    {
      unsigned char* phighdata = sel->GetPixelBuffer(vtkHardwareSelector::POINT_ID_HIGH24);

      for (auto pos : pixeloffsets)
      {
        unsigned int inval = 0;
        inval = rawphighdata[pos];
        inval = inval << 8;
        inval |= rawplowdata[pos + 2];
        inval = inval << 8;
        inval |= rawplowdata[pos + 1];
        inval = inval << 8;
        inval |= rawplowdata[pos];
        vtkIdType outval = pointArrayId->GetValue(inval);
        phighdata[pos] = (outval & 0xff000000) >> 24;
        phighdata[pos + 1] = (outval & 0xff00000000) >> 32;
        phighdata[pos + 2] = (outval & 0xff0000000000) >> 40;
      }
    }
  }

  unsigned char* rawclowdata = sel->GetRawPixelBuffer(vtkHardwareSelector::CELL_ID_LOW24);
  unsigned char* rawchighdata = sel->GetRawPixelBuffer(vtkHardwareSelector::CELL_ID_HIGH24);

  // do we need to do anything to the composite pass data?
  if (currPass == vtkHardwareSelector::COMPOSITE_INDEX_PASS)
  {
    unsigned char* compositedata = sel->GetPixelBuffer(vtkHardwareSelector::COMPOSITE_INDEX_PASS);

    vtkDataArray* compositeArray =
      this->CompositeIdArrayName ? cd->GetArray(this->CompositeIdArrayName) : nullptr;

    if (compositedata && (compositeArray && compositeArray->GetDataType() == VTK_UNSIGNED_INT) &&
      rawclowdata)
    {
      using UIntArrays =
        vtkTypeList::Create<vtkAOSDataArrayTemplate<unsigned int>, vtkConstantArray<unsigned int>>;
      using Dispatcher = vtkArrayDispatch::DispatchByArray<UIntArrays>;
      CompositeFunctor functor;
      if (!Dispatcher::Execute(
            compositeArray, functor, rawclowdata, rawchighdata, compositedata, pixeloffsets))
      {
        functor(compositeArray, rawclowdata, rawchighdata, compositedata, pixeloffsets);
      }
    }
  }

  // process the cellid array?
  if (currPass == vtkHardwareSelector::CELL_ID_LOW24)
  {
    vtkAOSDataArrayTemplate<vtkIdType>* cellArrayId = this->CellIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(cd->GetArray(this->CellIdArrayName))
      : nullptr;
    unsigned char* clowdata = sel->GetPixelBuffer(vtkHardwareSelector::CELL_ID_LOW24);

    if (rawclowdata)
    {
      for (auto pos : pixeloffsets)
      {
        unsigned int inval = 0;
        if (rawchighdata)
        {
          inval = rawchighdata[pos];
          inval = inval << 8;
        }
        inval |= rawclowdata[pos + 2];
        inval = inval << 8;
        inval |= rawclowdata[pos + 1];
        inval = inval << 8;
        inval |= rawclowdata[pos];
        vtkIdType outval = inval;
        if (cellArrayId)
        {
          outval = cellArrayId->GetValue(outval);
        }
        clowdata[pos] = outval & 0xff;
        clowdata[pos + 1] = (outval & 0xff00) >> 8;
        clowdata[pos + 2] = (outval & 0xff0000) >> 16;
      }
    }
  }

  if (currPass == vtkHardwareSelector::CELL_ID_HIGH24)
  {
    vtkAOSDataArrayTemplate<vtkIdType>* cellArrayId = this->CellIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(cd->GetArray(this->CellIdArrayName))
      : nullptr;
    unsigned char* chighdata = sel->GetPixelBuffer(vtkHardwareSelector::CELL_ID_HIGH24);

    if (rawchighdata)
    {
      for (auto pos : pixeloffsets)
      {
        unsigned int inval = 0;
        inval = rawchighdata[pos];
        inval = inval << 8;
        inval |= rawclowdata[pos + 2];
        inval = inval << 8;
        inval |= rawclowdata[pos + 1];
        inval = inval << 8;
        inval |= rawclowdata[pos];
        vtkIdType outval = inval;
        if (cellArrayId)
        {
          outval = cellArrayId->GetValue(outval);
        }
        chighdata[pos] = (outval & 0xff000000) >> 24;
        chighdata[pos + 1] = (outval & 0xff00000000) >> 32;
        chighdata[pos + 2] = (outval & 0xff0000000000) >> 40;
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLLowMemoryPolyDataMapper::UpdateMaximumPointCellIds(vtkRenderer* ren, vtkActor*)
{
  vtkPolyData* mesh = this->CurrentInput;
  vtkHardwareSelector* selector = ren->GetSelector();

  // our maximum point id is the is the index of the max of
  // 1) the maximum used value in our points array
  // 2) the largest used value in a provided pointIdArray
  // To make this quicker we use the number of points for (1)
  // and the max range for (2)
  vtkIdType maxPointId = mesh->GetPoints()->GetNumberOfPoints() - 1;
  if (mesh && mesh->GetPointData())
  {
    vtkAOSDataArrayTemplate<vtkIdType>* pointArrayId = this->PointIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(
          mesh->GetPointData()->GetArray(this->PointIdArrayName))
      : nullptr;
    if (pointArrayId)
    {
      maxPointId =
        maxPointId < pointArrayId->GetRange()[1] ? pointArrayId->GetRange()[1] : maxPointId;
    }
  }
  selector->UpdateMaximumPointId(maxPointId);

  // the maximum number of cells in a draw call is the max of
  // 1) the number of cells
  // 2) the max of any used call in a cellIdArray
  vtkIdType maxCellId = mesh->GetNumberOfCells() - 1;
  if (mesh && mesh->GetCellData())
  {
    vtkAOSDataArrayTemplate<vtkIdType>* cellArrayId = this->CellIdArrayName
      ? vtkArrayDownCast<vtkAOSDataArrayTemplate<vtkIdType>>(
          mesh->GetCellData()->GetArray(this->CellIdArrayName))
      : nullptr;
    if (cellArrayId)
    {
      maxCellId = maxCellId < cellArrayId->GetRange()[1] ? cellArrayId->GetRange()[1] : maxCellId;
    }
  }
  selector->UpdateMaximumCellId(maxCellId);
}
VTK_ABI_NAMESPACE_END;
