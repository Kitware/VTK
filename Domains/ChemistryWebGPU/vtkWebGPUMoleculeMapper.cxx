// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUMoleculeMapper.h"

#include "Private/vtkWebGPUMoleculeMapperInternals.h"

#include "vtkDataArray.h"
#include "vtkGlyph3DMapper.h"
#include "vtkIdTypeArray.h"
#include "vtkMolecule.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderWindow.h"
#include "vtkScalarsToColors.h"
#include "vtkSlangShaderManager.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkWebGPUMoleculeMapper);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUMoleculeMapper::CreateOverrideAttributes()
{
  return vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkWebGPUMoleculeMapper()
  : Internals(new vtkInternals(this))
{
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::~vtkWebGPUMoleculeMapper() = default;

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "ImpostorsActive: " << (this->ImpostorsActive ? "On\n" : "Off\n");
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::ReleaseGraphicsResources(vtkWindow* window)
{
  this->Internals->ReleaseGraphicsResources(window);
  this->ImpostorsActive = false;
  this->LatticeMapper->ReleaseGraphicsResources(window);
  this->Superclass::ReleaseGraphicsResources(window);
}

//------------------------------------------------------------------------------
vtkMTimeType vtkWebGPUMoleculeMapper::GetMTime()
{
  // The colors of the bonds come from objects that the application may change in place. The
  // actor asks the mapper again whether it is translucent when this time moves.
  vtkMTimeType time = this->Superclass::GetMTime();
  if (vtkDataArray* colors = this->GetIndividualBondColors())
  {
    time = std::max(time, colors->GetMTime());
  }
  if (vtkScalarsToColors* table = this->GetBondLookupTable())
  {
    time = std::max(time, table->GetMTime());
  }
  return time;
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::SetMapScalars(bool map)
{
  // The superclass hands this to its glyph mappers and keeps its own time. Whether the atoms
  // and the bonds are translucent may change with it, which an actor asks again when the time
  // of its mapper moves.
  const int atoms = this->AtomGlyphMapper->GetColorMode();
  const int bonds = this->BondGlyphMapper->GetColorMode();
  this->Superclass::SetMapScalars(map);
  if (this->AtomGlyphMapper->GetColorMode() != atoms ||
    this->BondGlyphMapper->GetColorMode() != bonds)
  {
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::UpdateAtomGlyphPolyData()
{
  this->Superclass::UpdateAtomGlyphPolyData();
  // The superclass leaves the ghost atoms out, and a selection would number the glyphs of the
  // atoms that are left from zero. Each glyph says which atom it is, as each cylinder of the
  // superclass says which bond it is.
  vtkMolecule* molecule = this->GetInput();
  vtkUnsignedCharArray* ghosts = molecule->GetAtomGhostArray();
  vtkNew<vtkIdTypeArray> ids;
  ids->SetName("Selection Ids");
  const vtkIdType count = molecule->GetNumberOfAtoms();
  for (vtkIdType atom = 0; atom < count; ++atom)
  {
    if (ghosts == nullptr || ghosts->GetValue(atom) != 1)
    {
      ids->InsertNextValue(atom);
    }
  }
  const bool numbered = ids->GetNumberOfTuples() == this->AtomGlyphPolyData->GetNumberOfPoints();
  if (numbered)
  {
    this->AtomGlyphPolyData->GetPointData()->AddArray(ids);
    this->AtomGlyphMapper->SetSelectionIdArray("Selection Ids");
  }
  this->AtomGlyphMapper->SetUseSelectionIds(numbered);
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::HasTranslucentPolygonalGeometry()
{
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    // The glyphs of the superclass are all that this build draws.
    return this->Superclass::HasTranslucentPolygonalGeometry();
  }
  return this->Internals->HasTranslucentColors();
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::Render(vtkRenderer* renderer, vtkActor* actor)
{
  using Path = vtkInternals::Path;
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  auto* wgpuActor = vtkWebGPUActor::SafeDownCast(actor);
  if (wgpuRenderer == nullptr || wgpuActor == nullptr)
  {
    this->ImpostorsActive = false;
    this->Superclass::Render(renderer, actor);
    return;
  }

  // A mapper may be shared by several actors and renderers, and each of them takes one of the
  // two paths on its own.
  const auto stage = wgpuRenderer->GetRenderStage();
  if (stage == vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources)
  {
    if (!this->Static && this->GetNumberOfInputConnections(0) > 0)
    {
      this->Update();
    }
    // The choice between the two paths is made here, and holds for the rest of the frame.
    // Without a molecule neither of them has anything to draw.
    vtkMolecule* molecule = this->GetInput();
    Path path = Path::Nothing;
    if (molecule != nullptr)
    {
      std::string reason;
      path = this->Internals->Synchronize(wgpuRenderer, wgpuActor, molecule, reason);
      if (path == Path::Glyphs)
      {
        // A glyph takes several times the room of an impostor, and the glyph mappers do not
        // stop at a buffer that the device turns down.
        this->UpdateGlyphPolyData();
        std::string limit;
        if (!this->Internals->GlyphsFit(renderer,
              this->RenderAtoms ? this->AtomGlyphPolyData->GetNumberOfPoints() : 0,
              this->RenderBonds ? this->BondGlyphPolyData->GetNumberOfPoints() : 0, limit))
        {
          path = Path::Nothing;
          reason = limit + (reason.empty() ? "" : "; it has no impostors because " + reason);
        }
      }
      // A build without Slang gives no reason: it draws glyphs and nothing else.
      if (this->Internals->SetFallbackReason(renderer, actor, reason))
      {
        if (path == Path::Nothing)
        {
          vtkErrorMacro(<< "Not drawing the molecule because " << reason << ".");
        }
        else
        {
          vtkWarningMacro(<< "Drawing the molecule with glyphs because " << reason << ".");
        }
      }
    }
    const Path previous = this->Internals->SetPath(renderer, actor, path);
    vtkWindow* window = renderer->GetRenderWindow();
    if (previous == Path::Glyphs && path != Path::Glyphs && !this->Internals->DrawsGlyphs(window))
    {
      // No actor draws the glyphs in this window any longer.
      this->AtomGlyphMapper->ReleaseGraphicsResources(window);
      this->BondGlyphMapper->ReleaseGraphicsResources(window);
    }
    unsigned int parts = static_cast<unsigned int>(path);
    if (path != Path::Nothing)
    {
      parts |= (this->RenderAtoms ? 4u : 0u) | (this->RenderBonds ? 8u : 0u) |
        (this->RenderLattice ? 16u : 0u);
    }
    if (path == Path::Glyphs)
    {
      // A glyph mapper that is given nothing to draw leaves what it drew before in the bundle.
      parts |= (this->AtomGlyphPolyData->GetNumberOfPoints() > 0 ? 32u : 0u) |
        (this->BondGlyphPolyData->GetNumberOfPoints() > 0 ? 64u : 0u);
    }
    // The render bundle of the renderer replays the draw calls it recorded. A mapper that is no
    // longer called, as that of the lattice or those of the glyphs, would stay in it.
    if (this->Internals->SetParts(renderer, actor, parts))
    {
      wgpuRenderer->InvalidateBundle();
    }
    this->ImpostorsActive = path == Path::Impostors;
  }

  const Path path = this->Internals->GetPath(renderer, actor);
  if (path == Path::Nothing)
  {
    return;
  }
  // The lattice is a handful of lines, which a mapper of the superclass draws. Its points and
  // cells are not atoms and bonds, which is what the ids of a selection are taken for, so it
  // is left out of a selection.
  const bool lattice = this->RenderLattice && wgpuRenderer->GetSelector() == nullptr;
  if (path == Path::Glyphs)
  {
    // The glyph mappers of the superclass follow the stages by themselves.
    if (this->RenderAtoms)
    {
      this->AtomGlyphMapper->Render(renderer, actor);
    }
    if (this->RenderBonds)
    {
      this->BondGlyphMapper->Render(renderer, actor);
    }
    if (lattice)
    {
      this->LatticeMapper->Render(renderer, actor);
    }
    return;
  }

  // The lattice goes first: it draws with the bind group of the actor, which the atoms and
  // bonds then replace.
  if (lattice)
  {
    vtkMolecule* molecule = this->GetInput();
    if (stage == vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources &&
      (molecule->GetMTime() > this->LatticePolyData->GetMTime() ||
        this->GetMTime() > this->LatticePolyData->GetMTime()))
    {
      this->UpdateLatticePolyData();
    }
    this->LatticeMapper->Render(renderer, actor);
  }
  if (stage == vtkWebGPURenderer::RenderStageEnum::RecordingCommands)
  {
    this->Internals->RecordDrawCommands(wgpuRenderer, wgpuActor);
  }
  this->TimeToDraw = 0.0001;
}

VTK_ABI_NAMESPACE_END
