// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUImageResliceMapper::vtkInternals
 * @brief   the device resources of vtkWebGPUImageResliceMapper
 *
 * Owns the 3D texture that holds the image, the lookup table texture, the
 * uniform buffers and the pipelines, and records the draw call.
 *
 * A vtkImageStack renders each of its images up to three times per frame, as
 * a matte, a color and a depth pass.  The passes differ in what they write
 * and in what the shader draws, and their uniforms are all written before
 * the frame is submitted, so each kind of pass gets its own uniform buffer,
 * bind group and pipeline.  For the same reason every prop that shares the
 * mapper has its own, and its own lookup table texture.
 *
 * The image itself is uploaded once per render window and shared by all the
 * props and renderers of that window.
 */

#ifndef vtkWebGPUImageResliceMapperInternals_h
#define vtkWebGPUImageResliceMapperInternals_h

#include "vtkWebGPUImageResliceMapper.h"

#include "Private/vtkWebGPUHandle.h"
#include "vtkCallbackCommand.h"
#include "vtkNew.h"
#include "vtkType.h"
#include "vtkWeakPointer.h"
#include "vtk_wgpu.h"

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
class vtkDataArray;
class vtkImageData;
class vtkImageProperty;
class vtkImageSlice;
class vtkProp;
class vtkRenderer;
class vtkScalarsToColors;
class vtkWebGPURenderWindow;
class vtkWindow;
class vtkWebGPURenderer;

class vtkWebGPUImageResliceMapper::vtkInternals
{
public:
  explicit vtkInternals(vtkWebGPUImageResliceMapper* self);
  ~vtkInternals();

  /**
   * Why this prop cannot be sliced on the GPU in this frame, or an empty
   * string when it can.
   */
  std::string GetFallbackReason(vtkRenderer* renderer, vtkImageSlice* prop);

  /**
   * Bring the textures, the uniforms and the pipeline of the current pass up
   * to date.  Returns false when a device resource could not be created.
   */
  bool SyncDeviceResources(vtkWebGPURenderer* renderer, vtkImageSlice* prop);

  /**
   * Record the draw call of the current pass.
   */
  void RecordDrawCommands(vtkWebGPURenderer* renderer, vtkImageSlice* prop);

  /**
   * Count a call to the mapper in the current frame of the renderer.  A prop that the
   * traversal of the renderer reaches more than once, as one that is in two vtkImageStack
   * objects, is drawn once per call, and each of those draw calls has a state of its own.
   */
  void CountCall(vtkWebGPURenderer* renderer, vtkImageSlice* prop);

  /**
   * Whether the last frame of this prop in this renderer was sliced on the
   * GPU, and a way to record it.  Returns true when the answer changed.
   */
  bool SetActive(vtkRenderer* renderer, vtkImageSlice* prop, bool active);
  bool GetActive(vtkRenderer* renderer, vtkImageSlice* prop) const;
  /**
   * Record why the last frame of this prop in this renderer was not sliced on the GPU, with an
   * empty string when it was.  Returns true when the reason changed.
   */
  bool SetFallbackReason(vtkRenderer* renderer, vtkImageSlice* prop, const std::string& reason);
  /**
   * True when a prop that shares the mapper was last drawn by the CPU path.
   */
  bool AnyInactive() const;

  /**
   * Release what belongs to one prop in one renderer, to one window, or all
   * of it when the window is null.
   */
  void ReleaseProp(vtkRenderer* renderer, vtkImageSlice* prop);
  void ReleaseGraphicsResources(vtkWindow* window);

private:
  // The layout of ResliceUniforms in ImageResliceMapper.wgsl.
  struct Uniforms
  {
    float SliceToClip[16];
    float SliceToIndex[16];
    float BoundsMin[4];
    float BoundsMax[4];
    float ColorShiftScale[4];
    float BackgroundColor[4];
    float BackingColor[4];
    float Checkerboard[4];
    float Material[4];
    std::uint32_t Modes[4];
    std::uint32_t Counts[4];
    std::uint32_t Table[4];
    std::uint32_t Ids[4];
    std::uint32_t WholeDimensions[4];
    std::int32_t TexelOffset[4];
    std::int32_t LastTexel[4];
    float ClippingPlanes[6][4];
    float Points[32][4];
  };
  static_assert(sizeof(Uniforms) == 960, "Uniforms must match ResliceUniforms in the shader");

  // How the voxels are stored, which decides how the shader declares the texture.
  enum class SampleKind
  {
    Float,
    SignedInteger,
    UnsignedInteger
  };

  struct VolumeFormat
  {
    WGPUTextureFormat Format = WGPUTextureFormat_Undefined;
    SampleKind Kind = SampleKind::Float;
    int BytesPerComponent = 0;
    int TextureComponents = 0;
    // The scalars have to be copied into a float array before the upload.
    bool ConvertToFloat = false;
  };

  // The lookup table of one prop as a texture: one texel per entry, then the colors for values
  // below the range, above the range, and for NaN.
  struct TableResources
  {
    vtkWebGPU::Texture Texture;
    vtkWebGPU::TextureView View;
    vtkScalarsToColors* Uploaded = nullptr;
    vtkMTimeType UploadTime = 0;
    double Range[2] = { 0.0, 0.0 };
    // vtkScalarsToColors::SetAlpha() does not modify the table.
    double Alpha = 1.0;
    std::uint32_t Size = 1;
    std::uint32_t Width = 0;
    // The entries are samples at regular steps from one end of the range to the other, to
    // interpolate between, instead of one color per bin.
    bool Interpolated = false;
    // What the texture holds. A table is modified each time it gets a range, which props that
    // share it under different windows and levels give it in turn, and its colors stay the same.
    std::vector<unsigned char> Colors;

    // Which of the command encoders of the window a draw call that reads the texture was last
    // prepared or recorded for, as DeviceResources counts them. Zero for a texture nothing has
    // read yet.
    std::uint64_t ReadFor = 0;

    // Returns false when the texture could not be created. viewChanged is set when the bind
    // groups that hold the previous view have to be made again. With keepContents, changed
    // colors go into a texture of their own and the one in use is left as it is.
    bool Update(vtkWebGPURenderWindow* window, vtkScalarsToColors* table, std::uint32_t size,
      bool interpolated, bool keepContents, bool& viewChanged);
    // Write \a colors, \a width texels of them, into the texture, or into a new one. Takes the
    // colors over.
    bool Upload(vtkWebGPURenderWindow* window, std::vector<unsigned char>& colors,
      std::uint32_t width, bool keepContents, bool& viewChanged);
  };

  // What one kind of pass draws one prop with, in one renderer.
  struct PassResources
  {
    vtkWeakPointer<vtkRenderer> Renderer;
    vtkWeakPointer<vtkImageSlice> Prop;
    // The prop of the renderer the draw call was prepared through, when there is one. A draw
    // call whose owner is gone is of no use to anyone.
    vtkWeakPointer<vtkProp> Owner;
    bool HasOwner = false;
    vtkWebGPU::Buffer UniformBuffer;
    vtkWebGPU::BindGroup BindGroup;
    // Borrowed from Pipelines.
    WGPURenderPipeline Pipeline = nullptr;
    Uniforms Written;
    bool HasWritten = false;
    // The draw call prepared before this one in the same renderer. Only compared.
    const void* Predecessor = nullptr;
    // Counts the changes of the bind group, of the pipeline and of the predecessor. The render
    // bundle of the renderer has to be recorded again when it was recorded with an earlier
    // generation, or when it does not hold this draw call at all, which is generation zero.
    std::uint64_t Generation = 1;
    std::uint64_t RecordedGeneration = 0;
    // The frame of the renderer in which the draw call was last recorded, and prepared.
    std::uint64_t RecordedFrame = 0;
    std::uint64_t PreparedFrame = 0;
    // Whether the renderer draws the prop with its translucent props, which come after the
    // opaque ones whatever the order of the props.
    bool Translucent = false;
  };

  // Renderer, prop, the matte, color and depth enables of the pass, which of the calls with
  // these that the owner makes in a traversal it is, and the owner: the prop of the renderer
  // that calls, which is the prop itself or the vtkImageStack or assembly that holds it. The
  // owner is only compared.
  using PassKey = std::tuple<vtkRenderer*, vtkImageSlice*, int, int, const void*>;
  // Sample kind, color format, depth format, color writes, depth writes, selection id writes.
  using PipelineKey = std::tuple<int, int, int, bool, bool, bool>;

  // Everything made with the device of one render window.
  struct DeviceResources
  {
    vtkWeakPointer<vtkWebGPURenderWindow> Window;
    // The device all of it was made with. A window can be given another one.
    vtkWebGPU::Device Device;
    // The command encoder the window had open when the mapper was last called, and how many of
    // them there have been. The reference keeps a later encoder from getting its address.
    vtkWebGPU::CommandEncoder OpenEncoder;
    std::uint64_t EncoderCount = 0;

    vtkWebGPU::Texture VolumeTexture;
    vtkWebGPU::TextureView VolumeView;
    VolumeFormat Format;
    // The size of the image the texture holds, and of the texture, which with Streaming may be
    // larger so that the part of the image the next slice needs still fits.
    int VolumeDimensions[3] = { 0, 0, 0 };
    int TextureDimensions[3] = { 0, 0, 0 };
    int VolumeComponents = 0;
    vtkDataArray* UploadedScalars = nullptr;
    vtkMTimeType UploadTime = 0;
    // As TableResources::ReadFor, for the volume texture. Both are kept with the texture and
    // not with the draw calls, which may be gone before the frame they drew in is submitted.
    std::uint64_t VolumeReadFor = 0;
    // The texture the device could not allocate, which is not asked for again once a
    // renderer has been refused it in two of its frames. RefusedIn holds the first of them.
    WGPUTextureFormat RefusedFormat = WGPUTextureFormat_Undefined;
    int RefusedDimensions[3] = { 0, 0, 0 };
    std::map<const void*, std::uint64_t> RefusedIn;
    bool RefusalConfirmed = false;

    vtkWebGPU::BindGroupLayout BindGroupLayout;
    int LayoutSampleKind = -1;
    // One shader module per sample kind.
    std::map<int, vtkWebGPU::ShaderModule> ShaderModules;
    std::map<PipelineKey, vtkWebGPU::RenderPipeline> Pipelines;
    std::map<vtkImageSlice*, TableResources> Tables;
    // A mapper may be drawn by several props, by several renderers, each with its own camera,
    // and by several passes of a vtkImageStack.
    std::map<PassKey, PassResources> Passes;

    // \a renderer is the one that is preparing its frame, and \a frame counts its frames. The
    // renderer is only compared. \a largest is how large a texture may be made for an input
    // that changes its size, as with Streaming, or null for a texture of the size of the input.
    bool UpdateVolumeTexture(vtkWebGPURenderWindow* window, const void* renderer,
      std::uint64_t frame, vtkImageData* input, vtkDataArray* scalars, const int* largest);
    bool EnsureBindGroupLayout(vtkWebGPURenderWindow* window);
    WGPURenderPipeline EnsurePipeline(vtkWebGPURenderWindow* window, vtkWebGPURenderer* renderer,
      bool colorWrite, bool depthWrite, bool idsWrite);
    void ForgetPasses();
    // Let go of the image texture, when no draw call uses it.
    void ReleaseVolume();
    // Notice that the window has another command encoder, which it has once the commands of
    // the previous one are on their way to the device.
    void FollowCommandEncoder(vtkWebGPURenderWindow* window);
    // Note that a draw call of \a prop is prepared or recorded for the command encoder the
    // window has open. Until the window submits its commands, the textures it reads have to
    // keep their contents.
    void MarkRead(vtkWebGPURenderWindow* window, vtkImageSlice* prop);
  };

  static VolumeFormat ChooseVolumeFormat(int scalarType, int components);
  /**
   * The number of entries a lookup table needs as a texture and how they are read, or zero
   * with a reason when a texture cannot give the colors the table gives.
   */
  static std::uint32_t ChooseTableSize(
    vtkScalarsToColors* table, std::uint32_t maximumWidth, bool& interpolated, std::string& reason);
  /**
   * Whether the 32 bit floats of the shader give the colors of the CPU, within a step of the
   * output, for these values under the window of \a property and its table.
   */
  static bool FloatsSuffice(vtkImageProperty* property, vtkScalarsToColors* table,
    vtkDataArray* scalars, double scalarScale, std::uint32_t tableSize, bool interpolated);

  // What the hardware selector is told about a prop.
  struct SelectionIdentity
  {
    // The position of the prop, or of the vtkImageStack that holds it, in the list the
    // renderer draws, plus one. Zero when the renderer does not know the prop.
    std::uint32_t PropId = 0;
    // False for a prop that is not pickable, and for the layers of a stack other than the
    // active one, which is the layer a stack is picked through.
    bool WritesIds = false;
    bool Pickable = true;
  };
  static SelectionIdentity GetSelectionIdentity(vtkWebGPURenderer* renderer, vtkImageSlice* prop);
  /**
   * The prop in the list of the renderer through which the mapper is being called for \a prop:
   * the prop itself, or the vtkImageStack or assembly that holds it. \a id gets its position
   * in the list. Null when the renderer does not know the prop. When it is not the renderer
   * that calls its props, as when a vtkRenderPass does, the renderer cannot say which one it
   * is: \a fromRenderer is false then and the result is the first prop that holds \a prop.
   */
  static vtkProp* GetOwner(vtkWebGPURenderer* renderer, vtkImageSlice* prop,
    vtkTypeUInt32* id = nullptr, bool* fromRenderer = nullptr);

  void FillUniforms(Uniforms& uniforms, vtkWebGPURenderer* renderer, vtkImageSlice* prop,
    vtkImageData* input, vtkScalarsToColors* table, const DeviceResources& device,
    const TableResources& tableResources, const SelectionIdentity& identity);

  // Matte, color and depth enables of the mapper, as the key of the current pass.
  int GetPassKey() const;
  // The key of the draw call the last counted call is about.
  PassKey GetCurrentPassKey(vtkWebGPURenderer* renderer, vtkImageSlice* prop) const;

  // Whether a draw call is still in use: its prop is visible and was drawn in the current or the
  // previous frame of its renderer.
  bool IsDrawn(const PassResources& pass) const;
  // Drop what was made with a device its window no longer has.
  void DropReplacedDevices();
  // Drop that, and what belongs to windows, renderers and props that no longer exist.
  void Prune();
  // Called when a renderer starts a frame. Switches off the draw calls the bundle of the
  // renderer holds, which are switched on again as they are prepared.
  void OnRendererStart(vtkRenderer* renderer);
  static void RendererStartCallback(vtkObject*, unsigned long, void* clientData, void*);
  void ObserveRenderer(vtkRenderer* renderer);

  // The path the last frame of a prop took in a renderer.
  struct PropState
  {
    vtkWeakPointer<vtkImageSlice> Prop;
    // True for the GPU.
    bool Active = false;
    // Why not, so that the warning is given once per reason.
    std::string FallbackReason;
  };

  struct RendererState
  {
    vtkWeakPointer<vtkRenderer> Renderer;
    unsigned long ObserverTag = 0;
    // Counts the frames of the renderer.
    std::uint64_t Frame = 1;
    // The calls of the current frame, per stage, owner, prop and kind of pass. In the
    // recording stage a null owner counts all the calls, whoever makes them.
    std::map<std::tuple<int, const void*, vtkImageSlice*, int>, int> Calls;
    // The draw calls prepared in the current frame for each prop and kind of pass, in the
    // order they were prepared in.
    std::map<std::pair<vtkImageSlice*, int>, std::vector<PassKey>> Prepared;
    std::map<vtkImageSlice*, PropState> Props;
  };
  // The state of a prop in a renderer, made when there is none.
  PropState& GetPropState(vtkRenderer* renderer, vtkImageSlice* prop);

  vtkWebGPUImageResliceMapper* Self;
  std::map<vtkWebGPURenderWindow*, DeviceResources> Devices;
  std::map<vtkRenderer*, RendererState> Renderers;
  vtkNew<vtkCallbackCommand> RendererObserver;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUImageResliceMapperInternals.h
