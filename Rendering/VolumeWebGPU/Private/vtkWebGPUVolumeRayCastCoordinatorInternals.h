// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUVolumeRayCastCoordinatorInternals
 * @brief   Shared device state of vtkWebGPUVolumeRayCastCoordinator
 *
 * Everything that is shared by the volumes of one pass lives here: the transfer function arrays,
 * the block buffer, the parameter buffers, the bind group and the pipeline. The per input
 * resources stay with the mapper that owns them and arrive as contributions.
 */

#ifndef vtkWebGPUVolumeRayCastCoordinatorInternals_h
#define vtkWebGPUVolumeRayCastCoordinatorInternals_h

#include "vtkWebGPUVolumeRayCastCoordinator.h"

#include "Private/vtkWebGPUHandle.h"               // for the reference counted handle wrappers
#include "Private/vtkWebGPUSlangParameterBlocks.h" // for the fields of a volume's Slang types
#include "Private/vtkWebGPUVolumeBrickPool.h"
#include "Private/vtkWebGPUVolumeRayCastContribution.h"

#include "vtkWeakPointer.h" // for the shader property a Slang program was compiled for
#include "vtk_wgpu.h"

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

class vtkRenderer;
class vtkWebGPURenderWindow;
class vtkWebGPUShaderProperty;

class vtkWebGPUVolumeRayCastCoordinator::vtkInternals
{
public:
  static constexpr int TableSize = vtkWebGPUVolumeTransferFunctionSize;

  explicit vtkInternals(vtkWebGPUVolumeRayCastCoordinator* self)
    : Self(self)
  {
  }

  /**
   * Take one input. Starts a new frame when the previous one was drawn, or when the same input
   * turns up twice, meaning a frame was gathered but never drawn. Returns false once full.
   */
  bool Offer(const vtkWebGPUVolumeRayCastContribution& contribution);

  /// March every gathered input and composite the result over the frame, once.
  void Render(vtkWebGPURenderWindow* window, vtkRenderer* renderer);

  void ReleaseGraphicsResources();
  /// Forget what a mapper contributed, because it is letting go of its resources.
  void Forget(vtkWebGPUVolumeRayCastMapper* mapper);

  std::size_t GetNumberOfContributions() const { return this->Contributions.size(); }

  /// Whether every brick the last frame wanted was there.
  bool WasComplete() const { return this->Complete; }
  /// How many light passes have been recorded.
  vtkTypeUInt64 GetNumberOfLightPasses() const { return this->LightPasses; }

  /// Whether the pass for this frame has already been recorded.
  bool Rendered = true;

  /// Render to image draws the volume alone into textures of this object's own, with the depth of
  /// the first sample that was visible where the selection ids otherwise go. The window's
  /// attachments are left alone, which is what makes the mode ignore the rest of the scene.
  bool RenderToImage = false;
  /// The window the last pass was drawn with, so the image can be read back afterwards. Not a
  /// reference: the render window outlives the coordinator it owns.
  vtkWebGPURenderWindow* LastWindow = nullptr;
  vtkWebGPU::Texture ImageColor;
  vtkWebGPU::TextureView ImageColorView;
  vtkWebGPU::Texture ImageDepth;
  vtkWebGPU::TextureView ImageDepthView;
  int ImageSize[2] = { 0, 0 };
  void EnsureImageTargets(vtkWebGPURenderWindow* window);
  /// Copy one of the two image targets back into \a output. Returns false when nothing has been
  /// drawn into them yet.
  bool ReadImage(vtkWebGPURenderWindow* window, bool depth, int scalarType, vtkImageData* output);

private:
  void BeginFrame();
  /// Drop everything built on the device, keeping what was gathered for this frame.
  void ReleaseDeviceResources();

  void UpdateTransferFunctions(vtkWebGPURenderWindow* window);
  void UpdateCells(vtkWebGPURenderWindow* window);
  /// Two steps of UpdateCells: what the transfer functions make of each brick of a volume, and of
  /// each of the cells of all of them.
  void UpdateBrickOpacity(std::size_t index, bool rangesChanged);
  void ClassifyCells(vtkWebGPURenderWindow* window, bool rangesChanged);
  void UpdateResidency(vtkWebGPURenderWindow* window, vtkRenderer* renderer);
  /// Send the page table, \a count entries of it, unless the device already holds the same.
  void WritePageTable(vtkWebGPURenderWindow* window, const void* table, std::size_t count);
  /// Whether the pass is one volume that can be kept whole, and keeping it so.
  bool WantsWholeVolume() const;
  void UpdateWholeVolume(vtkWebGPURenderWindow* window);
  void ReleaseWholeVolume();
  /// How many voxels a side the volumes are cut into: the pool's bricks, or more than any volume
  /// has when the pass keeps its volume whole, which makes one brick of it.
  int LayoutBrickSize() const;
  void UpdateDepthView(vtkWebGPURenderWindow* window);
  void UpdateUniforms(vtkWebGPURenderWindow* window, vtkRenderer* renderer);
  /// Two steps of UpdateUniforms: the id hardware selection knows each volume by, and where each
  /// volume's pages and cells start in the shared tables.
  void UpdatePropIds(vtkRenderer* renderer);
  void UpdateTableLayout();
  void UpdateBindGroup(vtkWebGPURenderWindow* window);
  /// Make the texture the light volume is kept in, or let go of it when nothing scatters.
  void UpdateLightTextures(vtkWebGPURenderWindow* window);
  /// Follow the lights through the volumes again when what they go through has changed.
  void UpdateLightVolume(vtkWebGPURenderWindow* window);
  /// Find or build the pipeline of this frame. False when it is one of a Slang program that
  /// WebGPU turns down, which the caller then replaces with another program.
  bool EnsurePipeline(vtkWebGPURenderWindow* window);
  /// Whether the pass runs the Slang programs: asked for by the global switch or by the shader
  /// property of any volume in it, since every volume is drawn by the one pipeline.
  bool UsesSlang() const;
  /// Compile the Slang ray caster with the types that a volume's shader property selects, and
  /// keep the buffer and the textures that hold their fields up to date.
  void UpdateSlangRayCast(vtkWebGPURenderWindow* window, vtkRenderer* renderer);
  void ReleaseSlangHooks();
  void EnsurePlaceholders(vtkWebGPURenderWindow* window);
  void RecordRenderPass(vtkWebGPURenderWindow* window);

  /// Check if volumes can potentially overlap based on their bounding boxes.
  bool VolumesCanOverlap() const;
  /// Check if all volumes have the same blend mode.
  bool AllBlendModesMatch(int& outMode) const;

  vtkWebGPUVolumeRayCastCoordinator* Self = nullptr;

  std::vector<vtkWebGPUVolumeRayCastContribution> Contributions;

  /// What each layer of the transfer function arrays currently holds, so unchanged inputs are
  /// not uploaded again.
  struct LayerState
  {
    vtkWebGPUVolumeRayCastMapper* Mapper = nullptr;
    int Port = -1;
    vtkMTimeType ContentTime = 0;
  };
  std::vector<LayerState> Layers;
  /// What the cells of each volume were last classified from: its scalars, which give the cells
  /// their ranges, and its transfer functions.
  struct CellLayerState
  {
    vtkWebGPUVolumeRayCastMapper* Mapper = nullptr;
    int Port = -1;
    vtkMTimeType ContentTime = 0;
    vtkMTimeType RangesTime = 0;
  };
  std::vector<CellLayerState> CellLayers;
  /// What each volume held when its bricks were last uploaded, so that a volume whose data has
  /// been replaced does not go on being drawn from what the pool still holds.
  std::map<const void*, vtkMTimeType> BrickContent;
  /// Where the pages and the acceleration cells of each contribution start in the shared tables.
  std::vector<std::uint32_t> PageOffsets;
  std::vector<std::uint32_t> CellOffsets;
  /// Where the scalar extremes of each contribution's cells start, and how many opacity
  /// functions it has a set of them for: none when nothing is known of its cells.
  std::vector<std::uint32_t> CellRangeOffsets;
  std::vector<int> CellFunctions;
  /// How many bricks each contribution is cut into, at the pool's brick size.
  std::vector<std::array<int, 3>> PageDimensions;
  /// Texture space to world space for each contribution, kept from the uniform update so that
  /// residency can be decided on where the bricks actually are.
  std::vector<std::array<double, 16>> VolumeMatrices;

  /// Bricks of every volume, and the table that says where each one landed.
  vtkWebGPUVolumeBrickPool Pool;
  bool Complete = true;

  /// A pass of one volume that fits on the device is not cut up at all. The volume is a texture
  /// of its own, bound where the pool of its kind would be, and the shader reads it without
  /// asking the page table where anything is: nothing is copied into bricks, no apron is sent,
  /// and a sample costs one read less. Streamed volumes, masked ones and passes of several
  /// volumes keep the pool.
  bool WholeVolume = false;
  vtkWebGPU::Texture WholeTexture;
  vtkWebGPU::TextureView WholeView;
  vtkWebGPUVolumeBrickPool::Kind WholeKind = vtkWebGPUVolumeBrickPool::Kind::Byte;
  int WholeDimensions[3] = { 0, 0, 0 };
  /// Whose voxels the texture holds, and as of when.
  const void* WholeOwner = nullptr;
  vtkMTimeType WholeTime = 0;
  bool WholeFilled = false;
  /// Whether the pass is allowed to leave bricks the transfer functions map to nothing out of
  /// the pool entirely, decided with the rest of the march in UpdateUniforms.
  bool SkipEmptyBricks = false;
  float EmptyThreshold = 0.0f;

  vtkWebGPU::Buffer GlobalUniformBuffer;
  vtkWebGPU::Buffer VolumeParamsBuffer;
  vtkWebGPU::Buffer PageBuffer;
  std::size_t PageBufferElements = 0;
  /// What the device already holds, so an unchanged table is not sent again.
  std::vector<unsigned char> PageTable;
  /// Counts the tables sent, each of which says other bricks are there than the last did.
  std::uint64_t PageTableGeneration = 0;

  /// Two floats per acceleration cell of every volume: the largest opacity the transfer
  /// functions map it to, and how much it varies.
  vtkWebGPU::Buffer CellBuffer;
  std::size_t CellBufferElements = 0;
  /// What the device classifies them from: the extremes of the scalars in each cell, sent when
  /// the data changes, and of each opacity function between any two of its entries, sent when a
  /// transfer function does. An edit therefore costs a small table and no pass over the cells.
  vtkWebGPU::Buffer CellRangeBuffer;
  std::size_t CellRangeElements = 0;
  /// The most bytes the device lets one storage binding span.
  std::uint64_t StorageBindingLimit = ~std::uint64_t(0);
  vtkWebGPU::Buffer OpacityExtremesBuffer;
  std::size_t OpacityExtremesElements = 0;
  vtkWebGPU::Buffer ClassificationParamsBuffer;
  std::size_t ClassificationParamsElements = 0;
  vtkWebGPU::ComputePipeline ClassificationPipeline;
  /// Whether the classification pipeline was built from the Slang program.
  bool ClassificationSlang = false;
  vtkWebGPU::BindGroup ClassificationBindGroup;
  /// The same question asked of each brick of the pool, on the host, since which bricks are
  /// fetched is decided there: the extremes of its cells for each function, and the largest
  /// opacity they map to.
  std::vector<std::vector<float>> BrickRanges;
  std::vector<std::vector<float>> BrickOpacity;
  /// The brick size those were worked out for.
  int BrickOpacitySize = 0;

  vtkWebGPU::Texture ColorTransferFunctions;
  vtkWebGPU::TextureView ColorTransferFunctionsView;
  vtkWebGPU::Texture OpacityTransferFunctions;
  vtkWebGPU::TextureView OpacityTransferFunctionsView;
  /// Two dimensional transfer functions, created only if some volume of the pass asks for one.
  vtkWebGPU::Texture Transfer2DFunctions;
  vtkWebGPU::TextureView Transfer2DFunctionsView;
  std::vector<LayerState> Transfer2DLayers;

  /// One row per label of the label map, one layer per volume. Only made when a volume of the
  /// pass is actually drawn through a label map, and remade when a longer one comes along.
  vtkWebGPU::Texture LabelTransferFunctions;
  vtkWebGPU::TextureView LabelTransferFunctionsView;
  std::vector<LayerState> LabelLayers;
  int LabelRows = 0;
  vtkWebGPU::Sampler TransferFunctionSampler;

  /// Depth left behind by the opaque geometry, rebuilt every frame because the attachment is
  /// recreated whenever the window is resized.
  vtkWebGPU::TextureView OpaqueDepthView;

  /// The device everything below was built on, so a renderer handed to another render window
  /// rebuilds rather than reaching across devices. Not a reference: the render window tears its
  /// device down in a particular order and must hold the last one.
  WGPUDevice DeviceIdentity = nullptr;

  vtkWebGPU::BindGroupLayout BindGroupLayout;
  vtkWebGPU::BindGroup BindGroup;
  /// What a pipeline is built for. The shader takes what the scene uses as constants, so that it
  /// does not decide per sample what cannot change within a frame, and each combination gets a
  /// pipeline of its own.
  struct PipelineKey
  {
    WGPUTextureFormat ColorFormat = WGPUTextureFormat_Undefined;
    bool RenderToImage = false;
    std::uint32_t VolumeCount = 0;
    std::uint32_t BlendMode = 0;
    /// The flags of the pass and of its volumes that the shader may find set.
    std::uint32_t PassFeatures = 0;
    std::uint32_t VolumeFeatures = 0;
    std::uint32_t ComponentLimit = 1;
    /// The pool all of the volumes are in, or PoolPerVolume when they are in several.
    std::uint32_t PoolKind = 0;
    /// Whether the volume is one texture rather than bricks in a pool.
    bool WholeVolume = false;
    /// The Slang program the pipeline runs, or nullptr when it runs the WGSL one.
    const void* SlangProgram = nullptr;
    /// What the bind group of the Slang types' fields holds.
    std::string SlangHookLayout;

    bool operator<(const PipelineKey& other) const
    {
      // Pointers to unrelated objects only have an order through their addresses.
      const auto program = reinterpret_cast<std::uintptr_t>(this->SlangProgram);
      const auto otherProgram = reinterpret_cast<std::uintptr_t>(other.SlangProgram);
      return std::tie(this->ColorFormat, this->RenderToImage, this->VolumeCount, this->BlendMode,
               this->PassFeatures, this->VolumeFeatures, this->ComponentLimit, this->PoolKind,
               this->WholeVolume, program, this->SlangHookLayout) <
        std::tie(other.ColorFormat, other.RenderToImage, other.VolumeCount, other.BlendMode,
          other.PassFeatures, other.VolumeFeatures, other.ComponentLimit, other.PoolKind,
          other.WholeVolume, otherProgram, other.SlangHookLayout);
    }
  };
  /// What this frame needs of its pipeline, worked out with the uniforms.
  PipelineKey Specialization;
  /// Kept once built, so that going back to a combination does not compile it again.
  std::map<PipelineKey, vtkWebGPU::RenderPipeline> Pipelines;
  /// The modules the pipelines were made from, by Slang program and by whether the volume is
  /// drawn into an image. The light pass of the WGSL shaders is another entry point of theirs.
  std::map<std::pair<const void*, bool>, vtkWebGPU::ShaderModule> ShaderModules;
  /// The modules of the light passes of Slang programs, each a program of its own. One that
  /// WebGPU did not take is kept as nullptr, so that it is not made again.
  std::map<const void*, vtkWebGPU::ShaderModule> LightModules;

  ///@{
  /// Volumetric scattering. The light volume holds how much of each light reaches every point
  /// its rays go through, four lights to a slab that is LightVolumeSize texels each way.
  /// A compute pass fills it whenever LightVolumeState, with what the pass itself adds to it,
  /// is no longer what the volume was built from. Whichever binding of the light volume a pass
  /// has no use for holds the stand in. LightVolumeSize is zero in a frame that has no light
  /// volume: one that does not scatter, or whose reach ends within what the march follows itself.
  /// The flags of the frame, as the uniforms have them.
  std::uint32_t PassFlags = 0;
  std::uint32_t LightVolumeSize = 0;
  std::uint32_t LightVolumeSlabs = 0;
  vtkWebGPU::Texture LightTexture;
  vtkWebGPU::TextureView LightView;
  std::uint32_t LightTextureSize[2] = { 0, 0 };
  vtkWebGPU::Texture LightStandIn;
  vtkWebGPU::TextureView LightStandInView;
  vtkWebGPU::BindGroup LightBindGroup;
  std::map<PipelineKey, vtkWebGPU::ComputePipeline> LightPipelines;
  std::vector<unsigned char> LightVolumeState;
  std::vector<unsigned char> LightVolumeBuilt;
  /// What the tables of a volume that hold an opacity came to when its content was last new, so
  /// that a change to its colours or to how it scatters does not follow the lights again.
  struct ExtinctionState
  {
    const void* Mapper = nullptr;
    int Port = 0;
    vtkMTimeType ContentTime = 0;
    std::uint64_t Digest = 0;
  };
  std::vector<ExtinctionState> Extinctions;
  std::string LightPassRejection;
  vtkTypeUInt64 LightPasses = 0;
  ///@}
  /// The one this frame draws with.
  vtkWebGPU::RenderPipeline Pipeline;
  WGPUTextureFormat PipelineColorFormat = WGPUTextureFormat_Undefined;
  /// The last Slang failure reported, so that a broken compile is reported once rather than
  /// every frame.
  std::string SlangError;

  /// The ray caster compiled from Slang. A failed compile has no WGSL, and one whose types
  /// failed to compile has the default types and the reason.
  struct SlangRayCastProgram
  {
    std::string WGSL;
    vtkWebGPUSlangInternals::Parameters Parameters;
    std::string Error;
    /// What WebGPU said of the WGSL when it did not take it, or of the bind group of the fields
    /// of the default types. Slang accepts modules whose WGSL is not valid, such as one that
    /// samples a texture with derivatives in a branch.
    mutable std::string Rejection;
    /// Whether it was compiled with the types of a shader property rather than the default ones.
    bool Selected = false;
    /// The light pass of the same types is a program of its own, so that types which do what only
    /// a fragment stage can, such as discard, still draw. It is compiled when a frame first has a
    /// light to follow: to WGSL, or to what Slang said when it would not compile.
    mutable bool LightTried = false;
    mutable std::string LightWGSL;
    mutable std::string LightError;
    /// A program compiled with search paths is that of one shader property at the time it was
    /// last modified. It is kept until that property is modified again or is gone.
    bool Watches = false;
    vtkWeakPointer<vtkObject> Watched;
    vtkMTimeType WatchedTime = 0;
  };
  /// Kept by what they were compiled for, since the pipelines refer to them.
  std::map<std::string, SlangRayCastProgram> SlangRayCastPrograms;
  /// The one this frame draws with, or nullptr when it draws with the WGSL shaders.
  const SlangRayCastProgram* SlangRayCast = nullptr;
  /// What WebGPU said of the pipelines of Slang programs that it did not take. A pipeline is of
  /// a program and of what is bound to its fields, so the same program is tried again with
  /// another texture or sampler.
  std::map<PipelineKey, std::string> SlangRejectedPipelines;
  /// What this frame's pipeline is built for when it draws the given Slang program, whose fields
  /// have the given layout, or the WGSL shaders when there is no program.
  PipelineKey MakePipelineKey(vtkWebGPURenderWindow* window, const SlangRayCastProgram* program,
    const std::string& hookLayout) const;
  /// What WebGPU said of the pipeline of a program with the textures of a shader property, when
  /// it turned that pipeline down before. nullptr when it has not.
  const std::string* SlangPipelineRejection(vtkWebGPURenderWindow* window, vtkRenderer* renderer,
    const SlangRayCastProgram& program, vtkWebGPUShaderProperty* property);
  /// What was last reported and through which mapper, so that each is told once of what goes
  /// wrong with its types rather than every frame. The mappers are only compared.
  std::string SlangRayCastError;
  const void* SlangRayCastErrorReporter = nullptr;
  std::set<std::pair<const void*, std::string>> SlangIgnoredSelections;
  const void* SlangConflictReporter = nullptr;
  /// The fields of the Slang types that a volume's shader property selects, bound as a group of
  /// their own after the pass's.
  vtkWebGPUSlangParameterBlocks SlangHooks;
  /// The shader property whose values the fields hold. Only compared, never dereferenced.
  const void* SlangHookProperty = nullptr;
  /// What WebGPU said of the bind group of a property's fields when it did not take it, with the
  /// property and the time it and its textures had last changed. The types are tried again once
  /// that time moves, since another texture may be one that WebGPU takes.
  std::string SlangBindingRejection;
  const void* SlangBindingRejectedProperty = nullptr;
  vtkMTimeType SlangBindingRejectedTime = 0;
  vtkWebGPU::BindGroupLayout SlangHookBindGroupLayout;
  vtkWebGPU::BindGroup SlangHookBindGroup;

  bool DepthAvailable = false;
  /// Renderer viewport in framebuffer pixels: origin x, origin y, width, height.
  float ViewportRectangle[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
  bool DrawFullScreen = false;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUVolumeRayCastCoordinatorInternals.h
