// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUMoleculeMapperInternals.h"

#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUSlangInternals.h"

#include "vtkAbstractArray.h"
#include "vtkDataArray.h"
#include "vtkDataSetAttributes.h"
#include "vtkFloatArray.h"
#include "vtkGlyph3DMapper.h"
#include "vtkHardwareSelector.h"
#include "vtkInformation.h"
#include "vtkLookupTable.h"
#include "vtkMatrix4x4.h"
#include "vtkMolecule.h"
#include "vtkPeriodicTable.h"
#include "vtkPoints.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkScalarsToColors.h"
#include "vtkShaderProperty.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkUnsignedCharArray.h"
#include "vtkUnsignedShortArray.h"
#include "vtkWebGPUActor.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"

#include "vtkMoleculeSlang.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

VTK_ABI_NAMESPACE_BEGIN

namespace
{

// The shader reads these as an array of f32, of AtomAttributes and of BondCylinder.
constexpr std::uint64_t PositionBytes = 3 * sizeof(float);
constexpr std::uint32_t AtomVertices = 4;
constexpr std::uint32_t BondVertices = 6;
// The largest buffer of vtkWebGPUGlyph3DMapper holds a matrix of sixteen floats for each glyph.
constexpr std::uint64_t GlyphBytes = 16 * sizeof(float);

// Bits of MoleculeBlock::options.x in vtkMoleculeSlang.slang.
constexpr std::uint32_t Lighting = 1u;
constexpr std::uint32_t AtomScalarColors = 2u;
constexpr std::uint32_t BondColorShift = 2u;
constexpr std::uint32_t BondSingleColor = 0u;
constexpr std::uint32_t BondAtomColors = 1u;
constexpr std::uint32_t BondOwnColors = 2u;
constexpr std::uint32_t TrimBonds = 16u;
constexpr std::uint32_t CullFront = 32u;
constexpr std::uint32_t CullBack = 64u;
constexpr std::uint32_t ShadeBothSides = 128u;

// The message of the validation error that the device caught since the matching push, if any.
std::string PopValidationScope(vtkWebGPUConfiguration* configuration)
{
  // The configurations share one instance, so another thread that processes its events may be
  // the one that runs the callback. The message is handed over with the flag.
  struct Outcome
  {
    std::atomic<bool> Done{ false };
    std::string Message;
  } outcome;
  WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
  callback.mode = WGPUCallbackMode_AllowProcessEvents;
  callback.userdata1 = &outcome;
  callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message,
                        void* data, void*)
  {
    auto* result = static_cast<Outcome*>(data);
    if (status == WGPUPopErrorScopeStatus_Success && type != WGPUErrorType_NoError)
    {
      result->Message = vtkWebGPUStringViewToStdString(message);
      if (result->Message.empty())
      {
        result->Message = "what the program needs is not valid";
      }
    }
    result->Done.store(true, std::memory_order_release);
  };
  wgpuDevicePopErrorScope(configuration->GetDevice(), callback);
  while (!outcome.Done.load(std::memory_order_acquire))
  {
    configuration->ProcessEvents();
  }
  return outcome.Message;
}

// Copy `bytes` of `data` into `buffer`, after replacing it when it has another size. A storage
// buffer cannot be empty, so one that has nothing to hold keeps room for `minimum` bytes.
bool Upload(vtkWebGPUConfiguration* configuration, vtkWebGPU::Buffer& buffer,
  std::uint64_t& capacity, const void* data, std::uint64_t bytes, std::uint64_t minimum,
  const char* label)
{
  const std::uint64_t needed = std::max(bytes, minimum);
  bool replaced = false;
  if (buffer == nullptr || capacity != needed)
  {
    buffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(needed,
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
      label));
    capacity = needed;
    replaced = true;
  }
  if (bytes > 0 && buffer != nullptr)
  {
    configuration->WriteBuffer(buffer, 0, data, bytes, label);
  }
  return replaced;
}

// The colors of the tuples of an array, four bytes each. The table of the periodic table looks
// its colors up by annotation, which compares a variant for every tuple, so an array of small
// integers such as atomic numbers is mapped once per value instead of once per tuple.
vtkSmartPointer<vtkUnsignedCharArray> MapColors(
  vtkScalarsToColors* table, vtkAbstractArray* scalars, int colorMode)
{
  // A table multiplies every opacity by its alpha, which it changes without a new time. That
  // alpha is the mapper's to set while it maps, as vtkMapper::MapScalars() sets it, and the
  // table gets its own back.
  struct OpaqueTable
  {
    vtkScalarsToColors* Table;
    double Alpha;
    explicit OpaqueTable(vtkScalarsToColors* lookup)
      : Table(lookup)
      , Alpha(lookup->GetAlpha())
    {
      this->Table->SetAlpha(1.0);
    }
    ~OpaqueTable() { this->Table->SetAlpha(this->Alpha); }
    OpaqueTable(const OpaqueTable&) = delete;
    void operator=(const OpaqueTable&) = delete;
  } opaque(table);
  auto* numbers = vtkUnsignedShortArray::FastDownCast(scalars);
  const vtkIdType count = scalars->GetNumberOfTuples();
  if (numbers != nullptr && numbers->GetNumberOfComponents() == 1 && count > 0)
  {
    const unsigned short* values = numbers->GetPointer(0);
    const vtkIdType distinct =
      static_cast<vtkIdType>(*std::max_element(values, values + count)) + 1;
    if (distinct < count)
    {
      vtkNew<vtkUnsignedShortArray> each;
      each->SetNumberOfTuples(distinct);
      std::iota(
        each->GetPointer(0), each->GetPointer(0) + distinct, static_cast<unsigned short>(0));
      const auto palette = vtk::TakeSmartPointer(table->MapScalars(each, colorMode, -1));
      if (palette == nullptr || palette->GetNumberOfComponents() != 4 ||
        palette->GetNumberOfTuples() != distinct)
      {
        return nullptr;
      }
      auto colors = vtkSmartPointer<vtkUnsignedCharArray>::New();
      colors->SetNumberOfComponents(4);
      colors->SetNumberOfTuples(count);
      const unsigned char* from = palette->GetPointer(0);
      unsigned char* to = colors->GetPointer(0);
      for (vtkIdType i = 0; i < count; ++i)
      {
        std::memcpy(to + 4 * i, from + 4 * values[i], 4);
      }
      return colors;
    }
  }
  auto colors = vtk::TakeSmartPointer(table->MapScalars(scalars, colorMode, -1));
  if (colors == nullptr || colors->GetNumberOfComponents() != 4 ||
    colors->GetNumberOfTuples() != count)
  {
    return nullptr;
  }
  return colors;
}

// A translucent actor's fragments go to the A-buffer of the renderer, as a surface's do. A
// selection reads ids, which are not blended, so it draws the actor as if it were opaque.
bool UsesDeepFramebuffer(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor)
{
  return renderer->GetSelector() == nullptr && renderer->GetUseDeepFramebufferTransparency() &&
    actor->HasTranslucentPolygonalGeometry();
}

// Whether the renderer draws shadows that fall on an actor, as vtkWebGPUPolyDataMapper decides
// it for a surface: an unlit actor has no light to shadow, and vtkProp::SHADOW_RECEIVER() keeps
// an actor from receiving shadows.
bool ReceivesShadows(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor)
{
  if (!renderer->HasShadows() || !actor->GetProperty()->GetLighting())
  {
    return false;
  }
  vtkInformation* keys = actor->GetPropertyKeys();
  return keys == nullptr || !keys->Has(vtkProp::SHADOW_RECEIVER()) ||
    keys->Get(vtkProp::SHADOW_RECEIVER()) != 0;
}

// Which of the variants of the program an actor draws with.
std::size_t VariantIndex(bool deepFramebuffer, bool shadows)
{
  return (deepFramebuffer ? 1u : 0u) | (shadows ? 2u : 0u);
}

void Transposed(vtkMatrix4x4* matrix, float* columns)
{
  for (int i = 0; i < 4; ++i)
  {
    for (int j = 0; j < 4; ++j)
    {
      columns[4 * i + j] = static_cast<float>(matrix->GetElement(j, i));
    }
  }
}

void Color(const unsigned char* rgb, float* rgba)
{
  for (int i = 0; i < 3; ++i)
  {
    rgba[i] = static_cast<float>(rgb[i]) / 255.f;
  }
  rgba[3] = 1.f;
}
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::vtkInternals(vtkWebGPUMoleculeMapper* self)
  : Self(self)
{
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::~vtkInternals() = default;

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::PropState& vtkWebGPUMoleculeMapper::vtkInternals::GetProp(
  vtkRenderer* renderer, vtkActor* actor)
{
  PropState& state = this->Props[std::make_pair(renderer, actor)];
  // ReleaseGraphicsResources lets go of the props of a window.
  state.Window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  return state;
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::Path vtkWebGPUMoleculeMapper::vtkInternals::SetPath(
  vtkRenderer* renderer, vtkActor* actor, Path path)
{
  PropState& state = this->GetProp(renderer, actor);
  const Path previous = state.Drawn;
  state.Drawn = path;
  return previous;
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::Path vtkWebGPUMoleculeMapper::vtkInternals::GetPath(
  vtkRenderer* renderer, vtkActor* actor) const
{
  const auto found = this->Props.find(std::make_pair(renderer, actor));
  return found != this->Props.end() ? found->second.Drawn : Path::Nothing;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::DrawsGlyphs(vtkWindow* window) const
{
  return std::any_of(this->Props.begin(), this->Props.end(),
    [window](const std::pair<const std::pair<vtkRenderer*, vtkActor*>, PropState>& prop)
    { return prop.second.Window == window && prop.second.Drawn == Path::Glyphs; });
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::SetParts(
  vtkRenderer* renderer, vtkActor* actor, unsigned int parts)
{
  PropState& state = this->GetProp(renderer, actor);
  const bool changed = state.Parts != parts;
  state.Parts = parts;
  return changed;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::SetFallbackReason(
  vtkRenderer* renderer, vtkActor* actor, const std::string& reason)
{
  PropState& state = this->GetProp(renderer, actor);
  if (reason == state.FallbackReason)
  {
    return false;
  }
  state.FallbackReason = reason;
  // Actors that share the mapper mostly share the reason, which is said once.
  return !reason.empty() &&
    std::none_of(this->Props.begin(), this->Props.end(),
      [&](const std::pair<const std::pair<vtkRenderer*, vtkActor*>, PropState>& prop)
      { return &prop.second != &state && prop.second.FallbackReason == reason; });
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::ReleaseGraphicsResources(vtkWindow* window)
{
  auto* wgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
  this->Devices.erase(wgpuWindow);
  for (auto it = this->Props.begin(); it != this->Props.end();)
  {
    it = (it->second.Window == wgpuWindow) ? this->Props.erase(it) : std::next(it);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::UpdatePositions(vtkMolecule* molecule)
{
  // vtkMolecule::SetAtomPosition moves the time of the molecule and not that of its points, and
  // so does everything else that changes a molecule. The positions are compared to the ones the
  // device has, which costs less than uploading them after a change to something else.
  const bool drawn = this->Self->RenderAtoms || this->Self->RenderBonds;
  const PositionsKey key{ molecule, molecule->GetMTime(), drawn };
  if (this->PositionsValid && key == this->PositionsBuiltFrom)
  {
    return;
  }
  this->PositionsBuiltFrom = key;

  vtkPoints* points = molecule->GetAtomicPositionArray();
  vtkDataArray* coordinates = points != nullptr ? points->GetData() : nullptr;
  // A molecule of which neither atoms nor bonds are drawn takes no room on the device.
  const vtkIdType atoms = drawn ? molecule->GetNumberOfAtoms() : 0;
  const bool complete = coordinates != nullptr && coordinates->GetNumberOfTuples() >= atoms &&
    coordinates->GetNumberOfComponents() == 3;
  const std::size_t count = complete ? 3 * static_cast<std::size_t>(atoms) : 0;
  // The points of a molecule are floats unless the application chose otherwise. They are
  // compared as they are, and other types are converted first.
  const float* data = nullptr;
  if (auto* floats = vtkFloatArray::FastDownCast(coordinates))
  {
    data = floats->GetPointer(0);
  }
  else if (complete)
  {
    this->PositionsScratch.resize(count);
    double point[3];
    for (vtkIdType i = 0; i < atoms; ++i)
    {
      coordinates->GetTuple(i, point);
      this->PositionsScratch[3 * i] = static_cast<float>(point[0]);
      this->PositionsScratch[3 * i + 1] = static_cast<float>(point[1]);
      this->PositionsScratch[3 * i + 2] = static_cast<float>(point[2]);
    }
    data = this->PositionsScratch.data();
  }
  if (this->PositionsValid && this->Positions.size() == count &&
    (count == 0 || std::memcmp(data, this->Positions.data(), count * sizeof(float)) == 0))
  {
    return;
  }
  this->Positions.assign(data, data + count);
  this->PositionsValid = true;
  this->PositionsBuilt.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::UpdateAtoms(vtkMolecule* molecule)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  const bool mapColors =
    (self->RenderAtoms && self->AtomColorMode == vtkMoleculeMapper::DiscreteByAtom) ||
    (self->RenderBonds && self->BondColorMode == vtkMoleculeMapper::DiscreteByAtom);
  vtkPeriodicTable* elements = self->PeriodicTable;
  vtkScalarsToColors* table = mapColors ? self->GetLookupTable() : nullptr;
  if (table != nullptr && !self->GetUseLookupTableScalarRange())
  {
    // As the glyph mappers of the superclass set it. The table of the periodic table looks
    // colors up by atomic number and has no range to set.
    table->SetRange(0, elements->GetNumberOfElements());
  }
  const int colorMode = self->AtomGlyphMapper->GetColorMode();
  AtomsKey key{ molecule, molecule->GetMTime(), self->AtomicRadiusType,
    self->AtomicRadiusArrayName != nullptr ? self->AtomicRadiusArrayName : "", mapColors, table,
    table != nullptr ? table->GetMTime() : 0, colorMode, self->GetUseLookupTableScalarRange(),
    self->GetInputArrayInformation(0)->GetMTime(), self->RenderAtoms || self->RenderBonds };
  if (this->AtomsValid && key == this->AtomsBuiltFrom)
  {
    return;
  }
  this->AtomsBuiltFrom = std::move(key);

  // A molecule changes its arrays in place and says so with its own time only, which also
  // moves when the atoms of a trajectory do. So the atoms are listed again, and uploaded
  // again only when the list differs.
  std::vector<AtomAttributes>& atoms = this->AtomsScratch;
  this->BuildAtoms(molecule, table, colorMode, atoms);
  if (this->AtomsValid && atoms.size() == this->Atoms.size() &&
    (atoms.empty() ||
      std::memcmp(atoms.data(), this->Atoms.data(), atoms.size() * sizeof(AtomAttributes)) == 0))
  {
    return;
  }
  this->Atoms.swap(atoms);
  this->AtomsValid = true;
  this->AtomsBuilt.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::BuildAtoms(vtkMolecule* molecule,
  vtkScalarsToColors* table, int colorMode, std::vector<AtomAttributes>& atoms)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  vtkPeriodicTable* elements = self->PeriodicTable;
  // The bonds take the places, the sizes and the colors of their atoms, drawn or not.
  const vtkIdType count = self->RenderAtoms || self->RenderBonds ? molecule->GetNumberOfAtoms() : 0;
  atoms.assign(static_cast<std::size_t>(count), AtomAttributes{ 1.f, 0xFFFFFFFFu });
  this->CustomRadii = false;
  this->AtomColorsMapped = false;
  this->AtomColorsTranslucent = false;
  if (count == 0)
  {
    return;
  }

  // The radius of each atom, before the scale factor of the mapper.
  int radiusType = self->AtomicRadiusType;
  if (radiusType == vtkMoleculeMapper::CustomArrayRadius)
  {
    vtkDataArray* radii = molecule->GetVertexData()->GetArray(self->AtomicRadiusArrayName);
    if (radii == nullptr)
    {
      vtkWarningWithObjectMacro(self,
        "AtomicRadiusType set to CustomArrayRadius, but no array named "
          << (self->AtomicRadiusArrayName != nullptr ? self->AtomicRadiusArrayName : "(null)")
          << " found in input VertexData.");
    }
    else if (radii->GetNumberOfTuples() != count)
    {
      vtkWarningWithObjectMacro(self,
        "'" << self->AtomicRadiusArrayName << "' array contains " << radii->GetNumberOfTuples()
            << " entries, but there are " << count << " atoms.");
    }
    else
    {
      this->CustomRadii = true;
      for (vtkIdType i = 0; i < count; ++i)
      {
        atoms[i].Radius = static_cast<float>(radii->GetComponent(i, 0));
      }
    }
  }
  else if (radiusType != vtkMoleculeMapper::UnitRadius)
  {
    if (radiusType != vtkMoleculeMapper::VDWRadius &&
      radiusType != vtkMoleculeMapper::CovalentRadius)
    {
      vtkWarningWithObjectMacro(self,
        "Unknown radius type: " << radiusType << ". Falling back to 'VDWRadius' ("
                                << vtkMoleculeMapper::VDWRadius << ").");
      radiusType = vtkMoleculeMapper::VDWRadius;
    }
    const bool covalent = radiusType == vtkMoleculeMapper::CovalentRadius;
    const auto radiusOf = [elements, covalent](unsigned short number)
    { return covalent ? elements->GetCovalentRadius(number) : elements->GetVDWRadius(number); };
    std::vector<float> byElement(elements->GetNumberOfElements() + 1u);
    for (std::size_t number = 0; number < byElement.size(); ++number)
    {
      byElement[number] = radiusOf(static_cast<unsigned short>(number));
    }
    vtkUnsignedShortArray* numbers = molecule->GetAtomicNumberArray();
    for (vtkIdType i = 0; i < count; ++i)
    {
      const unsigned short number = numbers->GetValue(i);
      // The periodic table warns about an element it does not know.
      atoms[i].Radius = number < byElement.size() ? byElement[number] : radiusOf(number);
    }
  }

  // A ghost atom is drawn by the process that owns it. Its bonds are still drawn here.
  vtkUnsignedCharArray* ghosts = molecule->GetAtomGhostArray();
  if (ghosts != nullptr && ghosts->GetNumberOfTuples() == count)
  {
    for (vtkIdType i = 0; i < count; ++i)
    {
      if (ghosts->GetValue(i) == 1)
      {
        atoms[i].Radius = -1.f;
      }
    }
  }

  if (table == nullptr)
  {
    return;
  }
  vtkAbstractArray* scalars = self->GetInputAbstractArrayToProcess(0, molecule);
  if (scalars == nullptr)
  {
    return;
  }
  if (scalars->GetNumberOfTuples() != count)
  {
    vtkErrorWithObjectMacro(self, "Color array size does not match number of atoms.");
    return;
  }
  table->Build();
  const auto colors = MapColors(table, scalars, colorMode);
  if (colors == nullptr)
  {
    return;
  }
  const unsigned char* rgba = colors->GetPointer(0);
  for (vtkIdType i = 0; i < count; ++i)
  {
    std::memcpy(&atoms[i].Color, rgba + 4 * i, 4);
    this->AtomColorsTranslucent |= rgba[4 * i + 3] < 255;
  }
  this->AtomColorsMapped = true;
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::UpdateCylinders(vtkMolecule* molecule)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  CylindersKey key{ molecule, molecule->GetMTime(), self->UseMultiCylindersForBonds,
    self->RenderBonds };
  if (this->CylindersValid && key == this->CylindersBuiltFrom)
  {
    return;
  }
  this->CylindersBuiltFrom = key;

  std::vector<BondCylinder>& cylinders = this->CylindersScratch;
  cylinders.clear();
  const vtkIdType bonds = molecule->GetNumberOfBonds();
  const vtkIdType atoms = molecule->GetNumberOfAtoms();
  vtkUnsignedShortArray* orders = molecule->GetBondOrdersArray();
  // A bond with no order, or with order zero, is not drawn. Bonds that the mapper does not
  // draw have no cylinders, which would count against what the device can hold.
  if (self->RenderBonds && bonds > 0 && orders != nullptr && orders->GetNumberOfTuples() >= bonds)
  {
    const bool multiple = self->UseMultiCylindersForBonds;
    cylinders.reserve(this->Cylinders.size());
    for (vtkIdType bond = 0; bond < bonds; ++bond)
    {
      const unsigned short order = orders->GetValue(bond);
      if (order == 0)
      {
        continue;
      }
      const vtkBond ends = molecule->GetBond(bond);
      const vtkIdType begin = ends.GetBeginAtomId();
      const vtkIdType end = ends.GetEndAtomId();
      if (begin < 0 || end < 0 || begin >= atoms || end >= atoms)
      {
        continue;
      }
      // A double or a triple bond is two or three cylinders side by side. Any other bond is one.
      const std::uint32_t count = multiple && (order == 2 || order == 3) ? order : 1;
      for (std::uint32_t slot = 0; slot < count; ++slot)
      {
        cylinders.push_back({ static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(end),
          static_cast<std::uint32_t>(bond), slot | (count << 8u) });
      }
    }
  }
  // The atoms of a trajectory move and its bonds stay.
  if (this->CylindersValid && cylinders.size() == this->Cylinders.size() &&
    (cylinders.empty() ||
      std::memcmp(
        cylinders.data(), this->Cylinders.data(), cylinders.size() * sizeof(BondCylinder)) == 0))
  {
    return;
  }
  this->Cylinders.swap(cylinders);
  this->CylindersValid = true;
  this->CylindersBuilt.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::UpdateBondColors(vtkMolecule* molecule)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  const bool ownColors =
    self->RenderBonds && self->BondColorMode == vtkMoleculeMapper::DiscreteByBond;
  vtkDataArray* scalars = ownColors ? self->GetIndividualBondColors() : nullptr;
  vtkScalarsToColors* table = ownColors ? self->GetBondLookupTable() : nullptr;
  BondColorsKey key{ molecule, molecule->GetMTime(), ownColors, scalars,
    scalars != nullptr ? scalars->GetMTime() : 0, table, table != nullptr ? table->GetMTime() : 0 };
  if (this->BondColorsValid && key == this->BondColorsBuiltFrom)
  {
    return;
  }
  this->BondColorsBuiltFrom = key;

  // As for the atoms: listed again, and uploaded again only when the list differs.
  std::vector<std::uint32_t>& colors = this->BondColorsScratch;
  this->BuildBondColors(molecule, scalars, table, colors);
  if (this->BondColorsValid && colors.size() == this->BondColors.size() &&
    (colors.empty() ||
      std::memcmp(colors.data(), this->BondColors.data(), colors.size() * sizeof(std::uint32_t)) ==
        0))
  {
    return;
  }
  this->BondColors.swap(colors);
  this->BondColorsValid = true;
  this->BondColorsBuilt.Modified();
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::BuildBondColors(vtkMolecule* molecule,
  vtkDataArray* scalars, vtkScalarsToColors* table, std::vector<std::uint32_t>& colors)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  colors.clear();
  this->BondColorsMapped = false;
  this->BondColorsTranslucent = false;
  if (!self->RenderBonds || self->BondColorMode != vtkMoleculeMapper::DiscreteByBond)
  {
    return;
  }
  const vtkIdType bonds = molecule->GetNumberOfBonds();
  const int components = scalars != nullptr ? scalars->GetNumberOfComponents() : 0;
  if (scalars == nullptr || scalars->GetNumberOfTuples() != bonds ||
    (components != 1 && components != 3 && components != 4))
  {
    vtkWarningWithObjectMacro(self,
      "DiscreteByBond needs IndividualBondColors with one tuple per bond and "
      "1, 3 or 4 components; using BondColor instead.");
    return;
  }
  // One component goes through the bond lookup table, which keeps its range, or through a
  // default table over the range of the array. Three or four components are colors already.
  int colorMode = VTK_COLOR_MODE_DIRECT_SCALARS;
  if (components == 1)
  {
    colorMode = VTK_COLOR_MODE_MAP_SCALARS;
    if (table == nullptr)
    {
      this->DefaultBondTable->SetRange(scalars->GetRange());
    }
  }
  if (table == nullptr || components != 1)
  {
    // The lookup table of the bonds is for values of one component. It has no say in colors.
    table = this->DefaultBondTable;
  }
  table->Build();
  const auto mapped = MapColors(table, scalars, colorMode);
  if (mapped == nullptr)
  {
    return;
  }
  colors.resize(static_cast<std::size_t>(bonds));
  const unsigned char* rgba = mapped->GetPointer(0);
  for (vtkIdType i = 0; i < bonds; ++i)
  {
    std::memcpy(&colors[i], rgba + 4 * i, 4);
    this->BondColorsTranslucent |= rgba[4 * i + 3] < 255;
  }
  this->BondColorsMapped = true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::HasTranslucentColors()
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  vtkMolecule* molecule = self->GetInput();
  if (molecule == nullptr)
  {
    return false;
  }
  this->UpdateAtoms(molecule);
  this->UpdateBondColors(molecule);
  return (this->AtomColorsMapped && this->AtomColorsTranslucent) ||
    (this->BondColorsMapped && this->BondColorsTranslucent);
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::UpdateDevice(
  vtkWebGPURenderWindow* window, DeviceData& device, std::string& reason)
{
  auto* configuration = window->GetWGPUConfiguration();
  const std::uint64_t atoms = this->Atoms.size();
  const std::uint64_t cylinders = this->Cylinders.size();
  const std::uint64_t bondColors = this->BondColors.size();
  WGPULimits limits = WGPU_LIMITS_INIT;
  wgpuDeviceGetLimits(window->GetDevice(), &limits);
  const std::uint64_t largest =
    std::max<std::uint64_t>({ atoms * PositionBytes, atoms * sizeof(AtomAttributes),
      cylinders * sizeof(BondCylinder), bondColors * sizeof(std::uint32_t) });
  if (largest > limits.maxStorageBufferBindingSize || largest > limits.maxBufferSize ||
    atoms > std::numeric_limits<std::uint32_t>::max() ||
    cylinders > std::numeric_limits<std::uint32_t>::max())
  {
    // Nothing is drawn until the molecule fits again, and the buffers of the molecule that did
    // fit are not kept for that long.
    const vtkWebGPU::Device kept = device.Device;
    device = DeviceData();
    device.Device = kept;
    for (auto& prop : this->Props)
    {
      if (prop.second.Window == window)
      {
        prop.second.BindGroup = nullptr;
      }
    }
    reason = "it needs a buffer of " + vtk::to_string(largest) + " bytes, and the device binds " +
      vtk::to_string(std::min(limits.maxStorageBufferBindingSize, limits.maxBufferSize)) +
      " bytes at most";
    return false;
  }

  bool replaced = false;
  if (device.Positions == nullptr || device.PositionsLoaded != this->PositionsBuilt.GetMTime())
  {
    replaced |=
      Upload(configuration, device.Positions, device.PositionsBytes, this->Positions.data(),
        this->Positions.size() * sizeof(float), PositionBytes, "MoleculeAtomPositions");
    device.PositionsLoaded = this->PositionsBuilt.GetMTime();
  }
  if (device.Atoms == nullptr || device.AtomsLoaded != this->AtomsBuilt.GetMTime())
  {
    replaced |= Upload(configuration, device.Atoms, device.AtomsBytes, this->Atoms.data(),
      atoms * sizeof(AtomAttributes), sizeof(AtomAttributes), "MoleculeAtomAttributes");
    device.AtomsLoaded = this->AtomsBuilt.GetMTime();
  }
  if (device.Cylinders == nullptr || device.CylindersLoaded != this->CylindersBuilt.GetMTime())
  {
    replaced |=
      Upload(configuration, device.Cylinders, device.CylindersBytes, this->Cylinders.data(),
        cylinders * sizeof(BondCylinder), sizeof(BondCylinder), "MoleculeBondCylinders");
    device.CylindersLoaded = this->CylindersBuilt.GetMTime();
  }
  if (device.BondColors == nullptr || device.BondColorsLoaded != this->BondColorsBuilt.GetMTime())
  {
    replaced |=
      Upload(configuration, device.BondColors, device.BondColorsBytes, this->BondColors.data(),
        bondColors * sizeof(std::uint32_t), sizeof(std::uint32_t), "MoleculeBondColors");
    device.BondColorsLoaded = this->BondColorsBuilt.GetMTime();
  }
  if (replaced)
  {
    device.Replaced.Modified();
  }
  if (device.Positions == nullptr || device.Atoms == nullptr || device.Cylinders == nullptr ||
    device.BondColors == nullptr)
  {
    reason = "a buffer for the molecule could not be created";
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::GlyphsFit(
  vtkRenderer* renderer, vtkIdType atoms, vtkIdType bonds, std::string& reason)
{
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || window->GetDevice() == nullptr)
  {
    return true;
  }
  WGPULimits limits = WGPU_LIMITS_INIT;
  wgpuDeviceGetLimits(window->GetDevice(), &limits);
  // vtkWebGPUConfiguration makes no buffer that is larger than a storage buffer may be.
  const std::uint64_t most = std::min(limits.maxStorageBufferBindingSize, limits.maxBufferSize);
  const std::uint64_t largest = GlyphBytes * static_cast<std::uint64_t>(std::max(atoms, bonds));
  if (largest <= most)
  {
    return true;
  }
  reason = "its glyphs need a buffer of " + vtk::to_string(largest) +
    " bytes, and the device makes buffers of " + vtk::to_string(most) + " bytes at most";
  return false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::UpdateShader(vtkWebGPURenderer* renderer,
  vtkWebGPUActor* actor, PropState& state, bool deepFramebuffer, bool shadows, std::string& reason)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  auto* configuration = state.Window->GetWGPUConfiguration();
  vtkShaderProperty* property = actor->GetShaderProperty();
  const std::pair<vtkShaderProperty*, vtkMTimeType> shader{ property,
    property != nullptr ? property->GetMTime() : 0 };
  if (!state.HasShader || state.Shader != shader)
  {
    // The types the property selects may have changed, and with them both programs.
    state.Shader = shader;
    state.HasShader = true;
    for (Variant& variant : state.Variants)
    {
      variant = Variant();
    }
    const std::string unsupported = vtkWebGPUSlangInternals::GetUnsupportedCustomizations(property);
    if (unsupported != state.UnsupportedCustomizations)
    {
      if (!unsupported.empty())
      {
        vtkWarningWithObjectMacro(self,
          << "Shader code is not supported on WebGPU; customize the Slang shader with typed hooks "
             "instead (IShaderHooks, see vtkWebGPUShaderProperty). Ignoring"
          << unsupported);
      }
      state.UnsupportedCustomizations = unsupported;
    }
  }

  static const vtkWebGPUSlangInternals::Program program{ vtkMoleculeSlang,
    { "atomVertex", "atomFragment", "bondVertex", "bondFragment" }, 1,
    vtkWebGPUSlangInternals::ParameterBinding };
  Variant& variant = state.Variants[VariantIndex(deepFramebuffer, shadows)];
  bool layoutChanged = state.Layout == nullptr;
  if (!variant.Compiled)
  {
    vtkSlangShaderManager::StringPairs defines;
    if (deepFramebuffer)
    {
      defines.emplace_back("VTK_DEEP_FRAMEBUFFER", "1");
    }
    if (shadows)
    {
      defines.emplace_back("VTK_SHADOWS", "1");
    }
    vtkWebGPUSlangInternals::ReportIgnoredSpecializations(
      self, program, property, state.IgnoredSpecializations);
    vtkWebGPUSlangInternals::Parameters parameters;
    std::string error;
    std::string customizationError;
    if (!vtkWebGPUSlangInternals::Compile(program, property, defines, variant.Source, parameters,
          error,
          self->GetObjectDescription() + (deepFramebuffer ? "-Translucent" : "-Opaque") +
            (shadows ? "-Shadows" : ""),
          &customizationError))
    {
      reason = "its Slang shader did not compile: " + error;
      return false;
    }
    if (customizationError != state.CustomizationError)
    {
      if (!customizationError.empty())
      {
        vtkErrorWithObjectMacro(self,
          << "Slang shading: " << customizationError << "; using the program's default types.");
      }
      state.CustomizationError = customizationError;
    }
    variant.Compiled = true;
    if (parameters != state.Slang.Plan)
    {
      state.Slang.Plan = parameters;
      state.Slang.CreateBuffers(configuration, self->GetObjectDescription());
      layoutChanged = true;
    }
  }

  // The textures and buffers that the fields of the Slang types name.
  // What cannot be bound is recorded and not reported: it is the reason the glyphs are drawn.
  layoutChanged |= state.Slang.UpdateTextures(renderer, property, actor->GetProperty(), nullptr);
  for (const auto& resource : state.Slang.Plan.Resources)
  {
    if (!state.Slang.HasTexture(resource))
    {
      reason =
        "a texture or buffer that the Slang types of its shader property declare is not set:" +
        state.Slang.TextureProblems;
      return false;
    }
  }
  if (!layoutChanged)
  {
    return true;
  }

  std::vector<WGPUBindGroupLayoutEntry> entries(5, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT);
  entries[0].binding = 0;
  entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
  entries[0].buffer.type = WGPUBufferBindingType_Uniform;
  entries[0].buffer.minBindingSize = sizeof(Block);
  // Only the vertex stage reads the molecule. It hands each fragment the one atom or bond that
  // the fragment is part of.
  for (std::uint32_t binding = 1; binding < 5; ++binding)
  {
    entries[binding].binding = binding;
    entries[binding].visibility = WGPUShaderStage_Vertex;
    entries[binding].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
  }
  state.Slang.AppendLayoutEntries(
    entries, static_cast<WGPUShaderStage>(WGPUShaderStage_Vertex | WGPUShaderStage_Fragment));
  WGPUBindGroupLayoutDescriptor descriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "MoleculeBindGroupLayout", WGPU_STRLEN };
  descriptor.entryCount = entries.size();
  descriptor.entries = entries.data();
  state.Layout = vtkWebGPU::BindGroupLayout::Acquire(
    wgpuDeviceCreateBindGroupLayout(configuration->GetDevice(), &descriptor));
  // Everything made with the previous layout goes with it.
  state.BindGroup = nullptr;
  for (Variant& other : state.Variants)
  {
    other.AtomPipeline = nullptr;
    other.BondPipeline = nullptr;
    other.Rejection.clear();
  }
  if (state.Layout == nullptr)
  {
    reason = "its bind group layout could not be created";
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUMoleculeMapper::vtkInternals::UpdatePipelines(vtkWebGPURenderer* renderer,
  PropState& state, Variant& variant, bool deepFramebuffer, std::string& reason)
{
  vtkWebGPURenderWindow* window = state.Window;
  auto* configuration = window->GetWGPUConfiguration();
  WGPUDevice device = window->GetDevice();

  // The layout of the renderer's bind group changes when it gains image based lighting or
  // shadow maps.
  std::vector<WGPUBindGroupLayout> layouts;
  renderer->PopulateBindgroupLayouts(layouts);
  if (layouts.empty() || layouts.front() == nullptr)
  {
    reason = "the renderer has no bind group";
    return false;
  }
  layouts.resize(1);
  layouts.push_back(state.Layout);
  const auto targets = std::make_tuple(layouts.front(), renderer->GetColorTextureFormat(),
    window->GetDepthStencilFormat(), window->GetPreferredSelectorIdsTextureFormat());
  if (variant.Targets == targets)
  {
    if (variant.AtomPipeline != nullptr && variant.BondPipeline != nullptr)
    {
      return true;
    }
    if (!variant.Rejection.empty())
    {
      // The same program for the same targets is not tried again in every frame.
      reason = variant.Rejection;
      return false;
    }
  }
  variant.AtomPipeline = nullptr;
  variant.BondPipeline = nullptr;
  variant.Rejection.clear();
  variant.Targets = targets;

  // A pipeline that WebGPU turns down draws nothing, so the program is checked as it is made
  // and the glyphs are drawn when it is turned down.
  wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
  if (variant.Module == nullptr)
  {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = vtkWebGPUMakeStringView(variant.Source);
    WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    moduleDescriptor.label = WGPUStringView{ "Molecule", WGPU_STRLEN };
    moduleDescriptor.nextInChain = &wgsl.chain;
    variant.Module =
      vtkWebGPU::ShaderModule::Acquire(wgpuDeviceCreateShaderModule(device, &moduleDescriptor));
  }

  WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  layoutDescriptor.label = WGPUStringView{ "MoleculePipelineLayout", WGPU_STRLEN };
  layoutDescriptor.bindGroupLayoutCount = layouts.size();
  layoutDescriptor.bindGroupLayouts = layouts.data();
  const auto layout =
    vtkWebGPU::PipelineLayout::Acquire(wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));

  // The color blends as a surface's does. The ids are names and replace what is there.
  WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
  blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
  blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blend.color.operation = WGPUBlendOperation_Add;
  blend.alpha.srcFactor = WGPUBlendFactor_One;
  blend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blend.alpha.operation = WGPUBlendOperation_Add;
  // A translucent fragment goes to the A-buffer of the renderer, which resolves it, and to
  // nothing else.
  const WGPUColorWriteMask writeMask =
    deepFramebuffer ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;
  WGPUColorTargetState colorTargets[2];
  colorTargets[0] = WGPU_COLOR_TARGET_STATE_INIT;
  colorTargets[0].format = std::get<1>(targets);
  colorTargets[0].blend = &blend;
  colorTargets[0].writeMask = writeMask;
  colorTargets[1] = WGPU_COLOR_TARGET_STATE_INIT;
  colorTargets[1].format = std::get<3>(targets);
  colorTargets[1].blend = nullptr;
  colorTargets[1].writeMask = writeMask;

  WGPUDepthStencilState depthStencil = WGPU_DEPTH_STENCIL_STATE_INIT;
  depthStencil.format = std::get<2>(targets);
  depthStencil.depthWriteEnabled = deepFramebuffer ? WGPUOptionalBool_False : WGPUOptionalBool_True;
  depthStencil.depthCompare = WGPUCompareFunction_LessEqual;

  const auto makePipeline = [&](const char* label, const char* vertex, const char* fragment)
  {
    WGPUFragmentState fragmentState = WGPU_FRAGMENT_STATE_INIT;
    fragmentState.module = variant.Module;
    fragmentState.entryPoint = WGPUStringView{ fragment, WGPU_STRLEN };
    fragmentState.targetCount = 2;
    fragmentState.targets = colorTargets;

    WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
    descriptor.layout = layout;
    descriptor.vertex.module = variant.Module;
    descriptor.vertex.entryPoint = WGPUStringView{ vertex, WGPU_STRLEN };
    descriptor.vertex.bufferCount = 0;
    descriptor.fragment = &fragmentState;
    descriptor.depthStencil = &depthStencil;
    // The proxies face the eye or lie beside it: neither side is culled.
    descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;
    descriptor.primitive.frontFace = WGPUFrontFace_CCW;
    descriptor.primitive.cullMode = WGPUCullMode_None;
    descriptor.multisample.count = 1;
    descriptor.multisample.mask = 0xFFFFFFFF;
    return vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &descriptor));
  };
  variant.AtomPipeline = makePipeline("MoleculeAtomPipeline", "atomVertex", "atomFragment");
  variant.BondPipeline = makePipeline("MoleculeBondPipeline", "bondVertex", "bondFragment");

  const std::string rejection = PopValidationScope(configuration);
  if (!rejection.empty() || variant.AtomPipeline == nullptr || variant.BondPipeline == nullptr)
  {
    variant.AtomPipeline = nullptr;
    variant.BondPipeline = nullptr;
    reason = "WebGPU turned its pipelines down: " +
      (rejection.empty() ? std::string("they could not be created") : rejection);
    variant.Rejection = reason;
    return false;
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::FillBlock(
  vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, bool translucent, Block& block)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  block = Block();

  // The block places the molecule in the world. The shader takes the view from the bind group
  // of the renderer, which is that of the camera in a frame and that of a light in its shadow
  // map, so the block does not change when the camera moves.
  actor->GetModelToWorldMatrix(this->World);
  vtkMatrix4x4::Invert(this->World, this->WorldModel);
  Transposed(this->World, block.Model);
  Transposed(this->WorldModel, block.WorldModel);
  // Radii are lengths of the molecule. They follow the scale of the actor, taken as uniform.
  double linear[3][3];
  for (int i = 0; i < 3; ++i)
  {
    for (int j = 0; j < 3; ++j)
    {
      linear[i][j] = this->World->GetElement(i, j);
    }
  }
  const double determinant =
    linear[0][0] * (linear[1][1] * linear[2][2] - linear[1][2] * linear[2][1]) -
    linear[0][1] * (linear[1][0] * linear[2][2] - linear[1][2] * linear[2][0]) +
    linear[0][2] * (linear[1][0] * linear[2][1] - linear[1][1] * linear[2][0]);
  const double scale = std::cbrt(std::abs(determinant));

  vtkProperty* property = actor->GetProperty();
  const bool atomColors =
    self->AtomColorMode == vtkMoleculeMapper::DiscreteByAtom && this->AtomColorsMapped;
  if (self->AtomColorMode == vtkMoleculeMapper::SingleColor)
  {
    Color(self->AtomColor, block.AtomColor);
  }
  else
  {
    // No array to color the atoms by: they take the color of the actor.
    const double* diffuse = property->GetDiffuseColor();
    for (int i = 0; i < 3; ++i)
    {
      block.AtomColor[i] = static_cast<float>(diffuse[i]);
    }
    block.AtomColor[3] = 1.f;
  }
  Color(self->BondColor, block.BondColor);

  const double* specular = property->GetSpecularColor();
  for (int i = 0; i < 3; ++i)
  {
    block.Specular[i] = static_cast<float>(specular[i]);
  }
  block.Specular[3] = static_cast<float>(property->GetSpecularPower());
  block.Material[0] = static_cast<float>(property->GetAmbient());
  block.Material[1] = static_cast<float>(property->GetDiffuse());
  block.Material[2] = static_cast<float>(property->GetSpecular());
  block.Material[3] = static_cast<float>(property->GetOpacity());
  block.Surface[0] = static_cast<float>(property->GetMetallic());
  block.Surface[1] = static_cast<float>(property->GetRoughness());

  // The radii of an array are used as they are.
  block.Sizes[0] =
    static_cast<float>((this->CustomRadii ? 1.0 : self->AtomicRadiusScaleFactor) * scale);
  block.Sizes[1] = static_cast<float>(self->BondRadius * scale);
  // The surfaces of the cylinders of one bond are about a third of their diameter apart.
  block.Sizes[2] = 2.6f * self->BondRadius;

  std::uint32_t bondColors = BondSingleColor;
  if (self->BondColorMode == vtkMoleculeMapper::DiscreteByAtom && this->AtomColorsMapped)
  {
    bondColors = BondAtomColors;
  }
  else if (self->BondColorMode == vtkMoleculeMapper::DiscreteByBond && this->BondColorsMapped)
  {
    bondColors = BondOwnColors;
  }
  // An atom or a bond is a shell with a near side, which is turned to the eye, and a far side.
  // The property may cull either.
  const bool cullFront = property->GetFrontfaceCulling();
  const bool cullBack = property->GetBackfaceCulling();
  // The types that a shader property selects may turn down a hit of a ray, as a clip hook does,
  // or move the atoms. An opaque pixel then shades the far side too, which shows where the near
  // side is turned down.
  auto* shaderProperty = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
  const bool customized = shaderProperty != nullptr && shaderProperty->HasSlang();
  // What is inside an opaque atom is hidden, unless such types cut the atoms open or move
  // them, or the near sides are culled and the insides show.
  const bool trim = self->RenderAtoms && !translucent && !cullFront && !customized;
  block.Options[0] = (property->GetLighting() ? Lighting : 0u) |
    (atomColors ? AtomScalarColors : 0u) | (bondColors << BondColorShift) |
    (trim ? TrimBonds : 0u) | (cullFront ? CullFront : 0u) | (cullBack ? CullBack : 0u) |
    (customized ? ShadeBothSides : 0u);
  block.Options[1] = static_cast<std::uint32_t>(this->Atoms.size());
  block.Options[2] = renderer->GetCurrentPropId();
}

//------------------------------------------------------------------------------
vtkWebGPUMoleculeMapper::vtkInternals::Path vtkWebGPUMoleculeMapper::vtkInternals::Synchronize(
  vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, vtkMolecule* molecule, std::string& reason)
{
  vtkWebGPUMoleculeMapper* self = this->Self;
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || window->GetDevice() == nullptr)
  {
    reason = "the render window has no WebGPU device";
    return Path::Glyphs;
  }
  if (!vtkSlangShaderManager::IsSlangAvailable())
  {
    // Glyphs are all that a build without Slang draws, which is no news to report in every
    // application that draws a molecule.
    return Path::Glyphs;
  }
  auto* configuration = window->GetWGPUConfiguration();
  PropState& state = this->GetProp(renderer, actor);
  state.AtomCount = 0;
  state.CylinderCount = 0;

  DeviceData& device = this->Devices[window];
  if (static_cast<WGPUDevice>(device.Device) != window->GetDevice())
  {
    // The window has another device than the one the buffers, the programs and the bind groups
    // were made with.
    device = DeviceData();
    device.Device = vtkWebGPU::Device::Reference(window->GetDevice());
    for (auto& prop : this->Props)
    {
      if (prop.second.Window == window)
      {
        PropState fresh;
        fresh.Drawn = prop.second.Drawn;
        fresh.Parts = prop.second.Parts;
        fresh.FallbackReason = prop.second.FallbackReason;
        fresh.Window = window;
        prop.second = std::move(fresh);
      }
    }
  }

  // The program comes first: an actor whose program cannot be used draws glyphs, and the
  // molecule is not uploaded for it.
  const bool deepFramebuffer = UsesDeepFramebuffer(renderer, actor);
  // A shadow reaches the surface program through ISurfaceSource::shadow() and the shadow() hook.
  bool shadows = ReceivesShadows(renderer, actor);
  if (shadows && !vtkWebGPUSlangInternals::HasShadowHook())
  {
    if (!this->WarnedAboutShadowHook)
    {
      vtkWarningWithObjectMacro(self,
        << "This SlangKit library has no shadow() hook, which the shadows of the renderer need: "
           "the molecule is drawn without the shadows that fall on it.");
      this->WarnedAboutShadowHook = true;
    }
    shadows = false;
  }
  if (!this->UpdateShader(renderer, actor, state, deepFramebuffer, shadows, reason))
  {
    return Path::Glyphs;
  }
  Variant& variant = state.Variants[VariantIndex(deepFramebuffer, shadows)];
  if (!this->UpdatePipelines(renderer, state, variant, deepFramebuffer, reason))
  {
    return Path::Glyphs;
  }

  this->UpdatePositions(molecule);
  this->UpdateAtoms(molecule);
  this->UpdateCylinders(molecule);
  this->UpdateBondColors(molecule);
  if (!this->UpdateDevice(window, device, reason))
  {
    // The glyphs take a transform for each atom and bond, which is several times as much.
    return Path::Nothing;
  }

  if (state.BlockBuffer == nullptr)
  {
    state.BlockBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(sizeof(Block),
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst), false,
      "MoleculeBlock"));
    state.BlockWritten = false;
    state.BindGroup = nullptr;
    if (state.BlockBuffer == nullptr)
    {
      reason = "a buffer for the molecule could not be created";
      return Path::Glyphs;
    }
  }
  if (state.BindGroup == nullptr || state.BuffersBound != device.Replaced.GetMTime())
  {
    std::vector<WGPUBindGroupEntry> entries(5, WGPU_BIND_GROUP_ENTRY_INIT);
    const WGPUBuffer buffers[5] = { state.BlockBuffer, device.Positions, device.Atoms,
      device.Cylinders, device.BondColors };
    const std::uint64_t sizes[5] = { sizeof(Block), device.PositionsBytes, device.AtomsBytes,
      device.CylindersBytes, device.BondColorsBytes };
    for (std::uint32_t binding = 0; binding < 5; ++binding)
    {
      entries[binding].binding = binding;
      entries[binding].buffer = buffers[binding];
      entries[binding].size = sizes[binding];
    }
    state.Slang.AppendBindGroupEntries(entries);
    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "MoleculeBindGroup", WGPU_STRLEN };
    descriptor.layout = state.Layout;
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    state.BindGroup =
      vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(window->GetDevice(), &descriptor));
    state.BuffersBound = device.Replaced.GetMTime();
    if (state.BindGroup == nullptr)
    {
      reason = "its bind group could not be created";
      return Path::Glyphs;
    }
  }

  // The block is written when its bytes are not the ones the device has.
  Block block;
  this->FillBlock(renderer, actor, actor->HasTranslucentPolygonalGeometry() != 0, block);
  std::array<unsigned char, sizeof(Block)> bytes;
  std::memcpy(bytes.data(), &block, sizeof(Block));
  if (!state.BlockWritten || bytes != state.Uploaded)
  {
    configuration->WriteBuffer(state.BlockBuffer, 0, bytes.data(), bytes.size(), "MoleculeBlock");
    state.Uploaded = bytes;
    state.BlockWritten = true;
  }
  state.Slang.Upload(configuration, actor->GetShaderProperty(), self,
    renderer->GetRenderWindow()->GetDesiredUpdateRate());

  state.AtomPipeline = variant.AtomPipeline;
  state.BondPipeline = variant.BondPipeline;
  state.AtomCount = self->RenderAtoms ? static_cast<std::uint32_t>(this->Atoms.size()) : 0;
  state.CylinderCount = self->RenderBonds ? static_cast<std::uint32_t>(this->Cylinders.size()) : 0;
  const PropState::Draw draw{ state.BindGroup, state.AtomPipeline, state.BondPipeline,
    state.AtomCount, state.CylinderCount };
  if (draw != state.Recorded)
  {
    // The render bundle of the renderer holds the draw calls as they were.
    state.Recorded = draw;
    renderer->InvalidateBundle();
  }
  return Path::Impostors;
}

//------------------------------------------------------------------------------
void vtkWebGPUMoleculeMapper::vtkInternals::RecordDrawCommands(
  vtkWebGPURenderer* renderer, vtkWebGPUActor* actor)
{
  const auto found = this->Props.find(std::make_pair(renderer, actor));
  if (found == this->Props.end() || found->second.BindGroup == nullptr)
  {
    return;
  }
  if (renderer->GetSelector() != nullptr && !actor->GetPickable())
  {
    return;
  }
  // The renderer goes through its props once for the opaque pass and once for the translucent
  // one. A-buffer fragments belong to the second.
  if (UsesDeepFramebuffer(renderer, actor) && !renderer->GetRecordingTranslucentPass())
  {
    return;
  }
  const PropState& state = found->second;
  // The bind group takes the place of the one the actor binds for a surface.
  if (renderer->GetUseRenderBundles())
  {
    WGPURenderBundleEncoder encoder = renderer->GetRenderBundleEncoder();
    wgpuRenderBundleEncoderSetBindGroup(encoder, 1, state.BindGroup, 0, nullptr);
    if (state.AtomCount > 0 && state.AtomPipeline != nullptr)
    {
      wgpuRenderBundleEncoderSetPipeline(encoder, state.AtomPipeline);
      wgpuRenderBundleEncoderDraw(encoder, AtomVertices, state.AtomCount, 0, 0);
    }
    if (state.CylinderCount > 0 && state.BondPipeline != nullptr)
    {
      wgpuRenderBundleEncoderSetPipeline(encoder, state.BondPipeline);
      wgpuRenderBundleEncoderDraw(encoder, BondVertices, state.CylinderCount, 0, 0);
    }
  }
  else
  {
    WGPURenderPassEncoder encoder = renderer->GetRenderPassEncoder();
    wgpuRenderPassEncoderSetBindGroup(encoder, 1, state.BindGroup, 0, nullptr);
    if (state.AtomCount > 0 && state.AtomPipeline != nullptr)
    {
      wgpuRenderPassEncoderSetPipeline(encoder, state.AtomPipeline);
      wgpuRenderPassEncoderDraw(encoder, AtomVertices, state.AtomCount, 0, 0);
    }
    if (state.CylinderCount > 0 && state.BondPipeline != nullptr)
    {
      wgpuRenderPassEncoderSetPipeline(encoder, state.BondPipeline);
      wgpuRenderPassEncoderDraw(encoder, BondVertices, state.CylinderCount, 0, 0);
    }
  }
}

VTK_ABI_NAMESPACE_END
