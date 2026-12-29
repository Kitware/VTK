// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUMoleculeMapper::vtkInternals
 * @brief   the device resources of vtkWebGPUMoleculeMapper
 *
 * The molecule becomes four storage buffers: the positions of the atoms, a radius and a color
 * for each atom, the cylinders of the bonds, and a color for each bond. They are built from the
 * molecule once, whatever the number of render windows, and each window's device holds a copy.
 * Each is rebuilt only when something it is made from changes.
 *
 * Everything else the shader needs of the mapper is in one uniform block per actor and renderer:
 * the actor's matrix and material, and the sizes and colors the mapper sets for the whole
 * molecule. It is compared with what the device holds and written when it differs. The view and
 * the projection come from the bind group of the renderer, which has those of the camera in a
 * frame and those of a light while the renderer draws its shadow map.
 *
 * The bind group of an actor replaces the one vtkWebGPUActor binds for a surface, in the same
 * slot: the uniform block, the four buffers, and the fields of the Slang types that the actor's
 * shader property selects.
 */

#ifndef vtkWebGPUMoleculeMapperInternals_h
#define vtkWebGPUMoleculeMapperInternals_h

#include "vtkWebGPUMoleculeMapper.h"

#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUSlangParameterBlocks.h"
#include "vtkNew.h"
#include "vtkTimeStamp.h"
#include "vtkType.h"
#include "vtk_wgpu.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkActor;
class vtkDataArray;
class vtkLookupTable;
class vtkMatrix4x4;
class vtkMolecule;
class vtkRenderer;
class vtkScalarsToColors;
class vtkShaderProperty;
class vtkWebGPUActor;
class vtkWebGPUConfiguration;
class vtkWebGPURenderWindow;
class vtkWebGPURenderer;
class vtkWindow;

class vtkWebGPUMoleculeMapper::vtkInternals
{
public:
  explicit vtkInternals(vtkWebGPUMoleculeMapper* self);
  ~vtkInternals();

  /**
   * What an actor draws of the molecule in a renderer.
   */
  enum class Path
  {
    Nothing,
    Impostors,
    Glyphs
  };

  /**
   * Bring the device up to date with the molecule, the mapper, the actor and the renderer. Returns
   * what the actor draws in this frame: impostors, or glyphs when impostors cannot be used, or
   * nothing when what the mapper draws of the molecule is too large for the device, which no
   * glyphs would fit either. The reason comes with the last two, unless it is that VTK was built
   * without Slang.
   */
  Path Synchronize(
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, vtkMolecule* molecule, std::string& reason);

  /**
   * Whether the device of the renderer can hold what the glyph mappers of the superclass make
   * for this many atoms and bond cylinders. They write to their buffers whether or not the
   * device made them. The reason comes with a no.
   */
  bool GlyphsFit(vtkRenderer* renderer, vtkIdType atoms, vtkIdType bonds, std::string& reason);

  /**
   * Record the draw calls of the atoms and the bonds into the render pass or the render bundle
   * of the renderer.
   */
  void RecordDrawCommands(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor);

  ///@{
  /**
   * What an actor draws in a renderer. SetPath returns what it drew before.
   */
  Path SetPath(vtkRenderer* renderer, vtkActor* actor, Path path);
  Path GetPath(vtkRenderer* renderer, vtkActor* actor) const;
  ///@}

  /**
   * Whether an actor draws glyphs in a renderer of the window.
   */
  bool DrawsGlyphs(vtkWindow* window) const;

  /**
   * Remember which parts of the molecule an actor draws in a renderer, as a set of bits. Returns
   * whether the set changed, which is when a render bundle no longer holds the right draw calls.
   */
  bool SetParts(vtkRenderer* renderer, vtkActor* actor, unsigned int parts);

  /**
   * Remember why an actor draws no impostors in a renderer, or with an empty reason that it
   * does. Returns whether the reason is to be reported: it is new for this actor, and no other
   * actor has it.
   */
  bool SetFallbackReason(vtkRenderer* renderer, vtkActor* actor, const std::string& reason);

  void ReleaseGraphicsResources(vtkWindow* window);

  /**
   * Whether a scalar color in use has an opacity below one.
   */
  bool HasTranslucentColors();

  /**
   * The uniform block, as MoleculeBlock in vtkMoleculeSlang.slang declares it. Matrices are
   * stored a column after another.
   */
  struct Block
  {
    float Model[16];
    float WorldModel[16];
    float AtomColor[4];
    float BondColor[4];
    float Specular[4];
    float Material[4];
    float Surface[4];
    float Sizes[4];
    std::uint32_t Options[4];
  };

  struct AtomAttributes
  {
    float Radius;
    std::uint32_t Color;
  };

  struct BondCylinder
  {
    std::uint32_t Begin;
    std::uint32_t End;
    std::uint32_t Bond;
    std::uint32_t Slot;
  };

  static_assert(sizeof(Block) == 240, "MoleculeBlock in vtkMoleculeSlang.slang is 240 bytes");
  static_assert(sizeof(AtomAttributes) == 8, "AtomAttributes in vtkMoleculeSlang.slang is 8 bytes");
  static_assert(sizeof(BondCylinder) == 16, "BondCylinder in vtkMoleculeSlang.slang is 16 bytes");

private:
  // What one render window's device holds of the molecule.
  struct DeviceData
  {
    // Kept so that a device the window gets later can be told from this one.
    vtkWebGPU::Device Device;
    vtkWebGPU::Buffer Positions;
    vtkWebGPU::Buffer Atoms;
    vtkWebGPU::Buffer Cylinders;
    vtkWebGPU::Buffer BondColors;
    std::uint64_t PositionsBytes = 0;
    std::uint64_t AtomsBytes = 0;
    std::uint64_t CylindersBytes = 0;
    std::uint64_t BondColorsBytes = 0;
    // When the arrays that the buffers hold were built.
    vtkMTimeType PositionsLoaded = 0;
    vtkMTimeType AtomsLoaded = 0;
    vtkMTimeType CylindersLoaded = 0;
    vtkMTimeType BondColorsLoaded = 0;
    // Modified when a buffer is replaced by another: bind groups hold the old one.
    vtkTimeStamp Replaced;
  };

  // The program with or without the output to the renderer's A-buffer, and with or without the
  // lookups of the renderer's shadow maps.
  struct Variant
  {
    bool Compiled = false;
    std::string Source;
    vtkWebGPU::ShaderModule Module;
    vtkWebGPU::RenderPipeline AtomPipeline;
    vtkWebGPU::RenderPipeline BondPipeline;
    // Why the device turned the pipelines down, when it did.
    std::string Rejection;
    std::tuple<WGPUBindGroupLayout, WGPUTextureFormat, WGPUTextureFormat, WGPUTextureFormat>
      Targets{ nullptr, WGPUTextureFormat_Undefined, WGPUTextureFormat_Undefined,
        WGPUTextureFormat_Undefined };
  };

  // What one actor holds in one renderer.
  struct PropState
  {
    // These three are kept when the rest is made again for another device.
    Path Drawn = Path::Nothing;
    unsigned int Parts = ~0u;
    std::string FallbackReason;

    vtkWebGPURenderWindow* Window = nullptr;

    // The shader property the program was compiled for.
    std::pair<vtkShaderProperty*, vtkMTimeType> Shader{ nullptr, 0 };
    bool HasShader = false;
    std::array<Variant, 4> Variants;
    vtkWebGPUSlangParameterBlocks Slang;
    std::string CustomizationError;
    std::string IgnoredSpecializations;
    std::string UnsupportedCustomizations;

    vtkWebGPU::BindGroupLayout Layout;
    vtkWebGPU::Buffer BlockBuffer;
    std::array<unsigned char, sizeof(Block)> Uploaded{};
    bool BlockWritten = false;
    vtkWebGPU::BindGroup BindGroup;
    vtkMTimeType BuffersBound = 0;

    // What RecordDrawCommands records. The render bundle is recorded again when it changes.
    using Draw = std::tuple<WGPUBindGroup, WGPURenderPipeline, WGPURenderPipeline, std::uint32_t,
      std::uint32_t>;
    Draw Recorded{ nullptr, nullptr, nullptr, 0, 0 };
    WGPURenderPipeline AtomPipeline = nullptr;
    WGPURenderPipeline BondPipeline = nullptr;
    std::uint32_t AtomCount = 0;
    std::uint32_t CylinderCount = 0;
  };

  PropState& GetProp(vtkRenderer* renderer, vtkActor* actor);

  ///@{
  /**
   * Build the arrays of the molecule, when what they are made from changed.
   */
  void UpdatePositions(vtkMolecule* molecule);
  void UpdateAtoms(vtkMolecule* molecule);
  void UpdateCylinders(vtkMolecule* molecule);
  void UpdateBondColors(vtkMolecule* molecule);
  ///@}

  bool UpdateDevice(vtkWebGPURenderWindow* window, DeviceData& device, std::string& reason);
  bool UpdateShader(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, PropState& state,
    bool deepFramebuffer, bool shadows, std::string& reason);
  bool UpdatePipelines(vtkWebGPURenderer* renderer, PropState& state, Variant& variant,
    bool deepFramebuffer, std::string& reason);
  void FillBlock(
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, bool translucent, Block& block);

  vtkWebGPUMoleculeMapper* Self;

  std::vector<float> Positions;
  std::vector<AtomAttributes> Atoms;
  std::vector<BondCylinder> Cylinders;
  std::vector<std::uint32_t> BondColors;
  vtkTimeStamp PositionsBuilt;
  vtkTimeStamp AtomsBuilt;
  vtkTimeStamp CylindersBuilt;
  vtkTimeStamp BondColorsBuilt;

  // A molecule changes its arrays in place and says so with its own time only, so each list
  // is made again when that time moves and uploaded again only when it differs from the last.

  // Molecule and its time, and whether atoms or bonds are drawn.
  using PositionsKey = std::tuple<vtkMolecule*, vtkMTimeType, bool>;
  PositionsKey PositionsBuiltFrom{ nullptr, 0, false };
  bool PositionsValid = false;
  std::vector<float> PositionsScratch;
  // Molecule and its time, radius type, radius array, whether colors are mapped, the lookup
  // table and its time, the color mode, whether the table keeps its range, the choice of the
  // array to color by, and whether atoms or bonds are drawn.
  using AtomsKey = std::tuple<vtkMolecule*, vtkMTimeType, int, std::string, bool, void*,
    vtkMTimeType, int, bool, vtkMTimeType, bool>;
  AtomsKey AtomsBuiltFrom;
  bool AtomsValid = false;
  std::vector<AtomAttributes> AtomsScratch;
  void BuildAtoms(vtkMolecule* molecule, vtkScalarsToColors* table, int colorMode,
    std::vector<AtomAttributes>& atoms);
  // Molecule and its time, whether double and triple bonds get a cylinder each, and whether
  // bonds are drawn.
  using CylindersKey = std::tuple<vtkMolecule*, vtkMTimeType, bool, bool>;
  CylindersKey CylindersBuiltFrom;
  bool CylindersValid = false;
  std::vector<BondCylinder> CylindersScratch;
  // Molecule and its time, whether bonds take their own colors, the array of colors and its
  // time, and the lookup table and its time.
  using BondColorsKey =
    std::tuple<vtkMolecule*, vtkMTimeType, bool, void*, vtkMTimeType, void*, vtkMTimeType>;
  BondColorsKey BondColorsBuiltFrom;
  bool BondColorsValid = false;
  std::vector<std::uint32_t> BondColorsScratch;
  void BuildBondColors(vtkMolecule* molecule, vtkDataArray* scalars, vtkScalarsToColors* table,
    std::vector<std::uint32_t>& colors);

  // The atoms have the radii of the array the mapper names, which are not scaled.
  bool CustomRadii = false;
  // The arrays hold colors, and whether one of them has an opacity below one.
  bool AtomColorsMapped = false;
  bool AtomColorsTranslucent = false;
  bool BondColorsMapped = false;
  bool BondColorsTranslucent = false;

  vtkNew<vtkLookupTable> DefaultBondTable;
  vtkNew<vtkMatrix4x4> World;
  vtkNew<vtkMatrix4x4> WorldModel;
  // A SlangKit library without the shadow() hook is reported once.
  bool WarnedAboutShadowHook = false;

  std::map<vtkWebGPURenderWindow*, DeviceData> Devices;
  std::map<std::pair<vtkRenderer*, vtkActor*>, PropState> Props;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUMoleculeMapperInternals.h
