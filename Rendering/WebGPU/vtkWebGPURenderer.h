// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPURenderer_h
#define vtkWebGPURenderer_h

#include "vtkRenderer.h"

#include "vtkRenderingWebGPUModule.h" // for export macro
#include "vtkSmartPointer.h"          // for ivar
#include "vtkWeakPtr.h"               // For vtkWeakPtr
#include "vtkWebGPUComputePipeline.h" // for the compute pipelines used by this renderer
#include "vtkWebGPUSurfaceLIC.h"      // for the surface LIC ivar
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO
#include "vtk_wgpu.h"                 // for webgpu C API

#include <algorithm>     // for std::max
#include <memory>        // for std::unique_ptr
#include <string>        // for the Slang errors already reported
#include <unordered_set> // for the set of actors rendered last frame
#include <vector>        // for the list of visible props

class vtkAbstractMapper;
class vtkCuller;
class vtkRenderState;
class vtkFrameBufferObjectBase;
class vtkOverrideAttribute;
VTK_ABI_NAMESPACE_BEGIN

class vtkHexagonalBokehBlurPass;
class vtkSSAOPass;
class vtkWebGPUComputeOcclusionCuller;
class vtkWebGPUFXAAFilter;
class vtkWebGPUDeepFramebuffer;
class vtkWebGPUEnvironmentMap;
class vtkWebGPUShadowMaps;
class vtkWebGPUImageProcessingStage;
class vtkWebGPUTexture;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPURenderer : public vtkRenderer
{
public:
  static vtkWebGPURenderer* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPURenderer, vtkRenderer);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  // get the complexity of the current lights as a int
  // 0 = no lighting
  // 1 = headlight
  // 2 = directional lights
  // 3 = positional lights
  enum LightingComplexityEnum
  {
    NoLighting = 0,
    Headlight = 1,
    Directional = 2,
    Positional = 3
  };
  vtkGetMacro(LightingComplexity, int);

  enum RenderStageEnum
  {
    AwaitingPreparation,
    SyncDeviceResources,
    RecordingCommands,
    Finished,
    RenderPostRasterization,
    // The render passes run without props before the device resources are synchronized, so that
    // they can tell the renderer how to draw this frame.
    ConfiguringPasses
  };

  /**
   * Clear the image to the background color.
   */
  void Clear() override;

  /**
   * Create an image.
   */
  void DeviceRender() override;

  /**
   * Updates / creates the various buffer necessary for the rendering of the props.
   * This is a chance for actors, mappers, cameras and lights to push their data
   * from a staging area (or) `vtkDataObject` subclasses into `WGPUBuffer` or `WGPUTexture`.
   */
  void UpdateBuffers();

  /**
   * Ask all props to update and draw any opaque and translucent
   * geometry. This includes both vtkActors and vtkVolumes
   * Returns the number of props that rendered geometry.
   */
  int UpdateGeometry(vtkFrameBufferObjectBase* fbo = nullptr) override;

  /**
   * Set up the buffers of a given vtkWebGPUComputePass.
   * Loops through all the actors of this renderer. If an access to the data attributes buffer of
   * the actor was requested by the user through
   * vtkWebGPUPolyDataMapper::AcquirePointAttributeComputeRenderBuffer(), we'll have to set up the
   * WebGPU buffer to access the point data attributes (if it belongs to the right compute pass).
   */
  void ConfigureComputeRenderBuffers(vtkSmartPointer<vtkWebGPUComputePipeline> computePipeline);

  /**
   * Sets the adapter and the device of the render window of this renderer to the compute pipelines
   * of this renderer
   */
  void ConfigureComputePipelines();

  /// @{
  /**
   * Returns the list of compute pipelines of this renderer that have been setup for execution
   * before/after the rendering pass
   */
  const std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>>& GetSetupPreRenderComputePipelines();
  const std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>>&
  GetSetupPostRenderComputePipelines();
  /// @}

  int UpdateLights() override;

  void SetEnvironmentTexture(vtkTexture* texture, bool isSRGB = false) override;

  /**
   * Values the PBR shading can display instead of the shaded color, to inspect its inputs and
   * intermediate terms. Colors are gamma encoded like the shaded color, scalars and normals are
   * shown as they are, normals being remapped from [-1, 1] to [0, 1].
   */
  enum PBRDebugViewEnum
  {
    PBR_DEBUG_VIEW_NONE = 0,
    PBR_DEBUG_VIEW_ALBEDO,
    PBR_DEBUG_VIEW_NORMAL,
    PBR_DEBUG_VIEW_ROUGHNESS,
    PBR_DEBUG_VIEW_METALLIC,
    PBR_DEBUG_VIEW_AMBIENT_OCCLUSION,
    PBR_DEBUG_VIEW_EMISSIVE,
    PBR_DEBUG_VIEW_F0,
    PBR_DEBUG_VIEW_NDOTV,
    PBR_DEBUG_VIEW_DIRECT_LIGHTING,
    PBR_DEBUG_VIEW_DIFFUSE_IBL,
    PBR_DEBUG_VIEW_SPECULAR_IBL
  };

  ///@{
  /**
   * Set/Get the value displayed by actors whose interpolation is PBR. Default is
   * PBR_DEBUG_VIEW_NONE, which displays the shaded color.
   */
  vtkSetClampMacro(PBRDebugView, int, PBR_DEBUG_VIEW_NONE, PBR_DEBUG_VIEW_SPECULAR_IBL);
  vtkGetMacro(PBRDebugView, int);
  ///@}

  ///@{
  /**
   * Set/Get the width and height, in texels, of the shadow map of each light that casts shadows
   * when UseShadows is on. A shadow map covers every prop that casts shadows, so a larger scene
   * needs a larger map for shadows that are as sharp. Default is 1024.
   *
   * Each light that casts shadows takes about resolution x resolution x 4 bytes, three times as
   * much while translucent props cast shadows: 64 MiB for four lights at 2048, 1 GiB for four
   * lights at 8192. The maps are kept while UseShadows is on and released when it is turned off.
   * The resolution is clamped to the largest texture of the device.
   */
  vtkSetClampMacro(ShadowMapResolution, int, 1, 8192);
  vtkGetMacro(ShadowMapResolution, int);
  ///@}

  void ReleaseGraphicsResources(vtkWindow* w) override;

  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  void SetRenderPassEncoder(WGPURenderPassEncoder renderEncoder)
  {
    this->WGPURenderEncoder = renderEncoder;
  }
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  WGPURenderPassEncoder GetRenderPassEncoder() { return this->WGPURenderEncoder; }

  ///@{
  /**
   * Get the color attachment that the geometry of this renderer is drawn into, and its format.
   * Pipelines that draw the geometry of this renderer must use this format.
   */
  WGPUTextureView GetColorTextureView();
  WGPUTextureFormat GetColorTextureFormat();
  ///@}

  /**
   * Get the format of the color attachment that the overlay props of this renderer are drawn
   * into. With FXAA, or with UseSSAO and no render pass, the renderer draws them into the render
   * window after the rest of the frame, past its image processing stages; otherwise it is
   * GetColorTextureFormat().
   */
  WGPUTextureFormat GetOverlayColorTextureFormat();

  /**
   * Whether the overlay props of this renderer are drawn into the color texture of an image
   * processing stage rather than into the render window. That texture starts out transparent and
   * a stage may composite it over the frame below by its alpha, so overlays drawn into it must
   * write their coverage into its alpha.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  bool DrawsOverlaysIntoImageProcessingStage() const
  {
    return !this->DeferOverlayProps && !this->ImageProcessingStages.empty();
  }

  /**
   * Add the stage of an image processing pass of the WebGPU backend, such as
   * vtkWebGPUToneMappingPass. The passes call this while the renderer configures its render
   * passes. The renderer then draws into the color texture of the last stage that was added. Once
   * it has recorded its commands, each stage processes its texture into the texture of the stage
   * added before it, and the first one into the render window. The stages of the pass that blurs
   * the background are kept apart, and the first one resolves into the color texture of the
   * geometry instead.
   */
  VTK_WRAPEXCLUDE void AddImageProcessingStage(vtkWebGPUImageProcessingStage* stage);

  /**
   * Whether the render pass that draws the geometry of this frame has to clear the color texture
   * first. The color texture of an image processing stage only holds the frame of this renderer,
   * unless the blurred background or an occlusion culler already drew part of the frame into it.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  bool ShouldClearColorTexture() const
  {
    return !this->ImageProcessingStages.empty() && this->DrawBackgroundInClearPass &&
      !this->BackgroundRecorded;
  }

  /**
   * Set the size of the attachments that a render pass draws the geometry of this frame into,
   * when it is not the size of the render window. The deep framebuffer is allocated for this
   * size. The pass calls this while the renderer configures its render passes.
   */
  void SetDeepFramebufferSize(int width, int height)
  {
    this->DeepFramebufferSize[0] = width;
    this->DeepFramebufferSize[1] = height;
  }

  /**
   * Composite the translucent fragments that this frame collected in the deep framebuffer over
   * `colorView` and `idsView`, in a render pass of its own. `depthTexture` holds the depth of the
   * opaque geometry, and the rectangle is the viewport that the geometry was drawn with. A render
   * pass that begins a render pass encoder for the geometry of this renderer calls this after it
   * ends that encoder. Does nothing when the frame collected no translucent fragments.
   */
  void ResolveDeepFramebuffer(WGPUTextureView colorView, WGPUTextureView idsView,
    WGPUTexture depthTexture, int x, int y, int width, int height);

  WGPURenderBundleEncoder GetRenderBundleEncoder() { return this->WGPUBundleEncoder; }
  WGPUBindGroup GetSceneBindGroup() { return this->SceneBindGroup; }

  void PopulateBindgroupLayouts(std::vector<WGPUBindGroupLayout>& layouts)
  {
    layouts.emplace_back(this->SceneBindGroupLayout);
  }

  /// @{
  /**
   * Adds a compute pipeline to the renderer that will be executed each frame before/after the
   * rendering pass.
   */
  void AddPreRenderComputePipeline(vtkSmartPointer<vtkWebGPUComputePipeline> pipeline);
  void AddPostRenderComputePipeline(vtkSmartPointer<vtkWebGPUComputePipeline> pipeline);
  /// @}

  /**
   * Returns the list of the actors that were rendered last frame
   */
  std::unordered_set<vtkProp*> GetPropsRendered() { return this->PropsRendered; }

  ///@{
  /**
   * Set/Get the usage of render bundles. The default value is true.
   * Render bundles are a performance optimization that minimize CPU time when many
   * WGPURenderPassEncoder::Draw calls are used.
   *
   * @note Render bundles and cullers are mutually exclusive. A bundle is a fixed list of
   * draw commands replayed across frames, whereas a culler resizes the prop list on every
   * camera move, so the two cannot both drive what gets drawn. While render bundles are
   * enabled, DeviceRender() restores the prop list that the cullers shortened, and every
   * visible prop is recorded into the bundle. Props outside the view frustum then cost a
   * draw command whose geometry the GPU discards at clip.
   *
   * Turn this off in applications where culling must actually cut work, such as those using
   * vtkWebGPUComputeFrustumCuller or vtkWebGPUComputeOcclusionCuller. Adding a culler while
   * render bundles are enabled warns once, from DeviceRender().
   */
  vtkSetMacro(UseRenderBundles, bool);
  vtkBooleanMacro(UseRenderBundles, bool);
  vtkGetMacro(UseRenderBundles, bool);
  ///@}

  /**
   * Collect translucent fragments into a per-pixel deep framebuffer (an
   * A-buffer) and composite them in depth order afterwards, instead of blending
   * them in raster order, making translucency independent of draw order.
   *
   * On by default. Turn it off to fall back to blending in draw order, which
   * costs no extra memory and no resolve pass, at the price of a result that
   * depends on the order the geometry was drawn in.
   */
  vtkSetMacro(UseDeepFramebufferTransparency, bool);
  vtkBooleanMacro(UseDeepFramebufferTransparency, bool);
  vtkGetMacro(UseDeepFramebufferTransparency, bool);

  /**
   * The per-pixel fragment lists used when UseDeepFramebufferTransparency is on.
   * Created on demand, including before the first render. GPU storage is allocated
   * only when translucent geometry is rendered.
   */
  vtkWebGPUDeepFramebuffer* GetDeepFramebuffer();

  ///@{
  /** Initial node-pool budget, in average layers per window pixel (default 8). */
  void SetDeepFramebufferAverageLayersPerPixel(vtkTypeUInt32 layers);
  vtkTypeUInt32 GetDeepFramebufferAverageLayersPerPixel();
  ///@}
  ///@{
  /** Maximum node-pool bytes. Zero (default) uses the device limit. */
  void SetDeepFramebufferMaximumMemoryInBytes(vtkTypeUInt64 bytes);
  vtkTypeUInt64 GetDeepFramebufferMaximumMemoryInBytes();
  ///@}
  ///@{
  /** Automatically grow the node pool after overflow. On by default. */
  void SetDeepFramebufferAutoResize(bool enable);
  bool GetDeepFramebufferAutoResize();
  vtkBooleanMacro(DeepFramebufferAutoResize, bool);
  ///@}
  ///@{
  /** Nearest fragments retained per pixel, from 1 to 64 (default 16). */
  vtkSetClampMacro(DeepFramebufferMaximumLayersPerPixel, int, 1, 64);
  vtkGetMacro(DeepFramebufferMaximumLayersPerPixel, int);
  ///@}
  /**
   * Return vtkWebGPUDeepFramebuffer::FrameStatus flags for the current frame.
   * Call after Render(). With wait, finish readback before returning. Ordinary
   * Render() requests asynchronous statistics automatically.
   */
  VTK_MAYSUSPEND int ReadDeepFramebufferStatistics(bool wait = false);

  /** Request automatic feedback after the window has submitted this frame. */
  VTK_MAYSUSPEND void UpdateDeepFramebufferStatistics();

  /**
   * Ensure the deep framebuffer and its bind group exist and match the current
   * viewport. Returns false if transparency is off or the resources could not be
   * allocated, in which case callers must fall back to ordinary blending.
   */
  bool PrepareDeepFramebuffer();

  /**
   * Layout and bind group holding the deep framebuffer's storage buffers. Bound
   * as the last group of a translucent pipeline. Null unless
   * PrepareDeepFramebuffer() has succeeded.
   */

  /**
   * Query the stage in the rendering process.
   * This property tells the actors and mappers what should be done in their `Render` calls.
   * When it is equal to `UpdatingBuffers`, the actors and mappers can upload data into wgpu
   * buffers. When it is equal to `RecordingCommands`, the mappers should record draw commands,
   * pipeline changes and bindgroup changes into the render pass encoder or a render bundle encoder.
   * Finally, when it is in `RenderPostRasterization` stage, only the actors added into the list
   * of post rasterization actors, and whose mappers support post rasterization will be rendered.
   */
  vtkGetEnumMacro(RenderStage, RenderStageEnum);

  /**
   * The prop that was drawn with `id` in the ids attachment, or nullptr when the
   * id names no prop.
   *
   * The ids are indices into the list of props this renderer actually draws, so
   * only this renderer can turn one back into a prop. That list is not the same
   * as its visible props: a blurred skybox is held aside as the background prop
   * and never enters it, and when render bundles are off it is the culled list.
   * Numbering the visible props independently therefore goes wrong as soon as
   * either of those applies.
   */
  vtkProp* GetPropWithId(vtkTypeUInt32 id);

  /**
   * The id of the prop this renderer is drawing: its position in the list that
   * GetPropWithId() reads. A mapper whose prop is not in that list itself, as
   * the images of a vtkImageStack and the parts of an assembly are not, writes
   * this id into the ids attachment, so that a selection names the prop the
   * renderer holds. When a vtkRenderPass goes through the props, the id is that
   * of the prop the pass names with SetCurrentProp(). Outside of a call to one
   * of the props, and when a pass does not say which one it renders, it is an
   * id that no prop has, for which GetPropWithId() returns nullptr.
   */
  vtkTypeUInt32 GetCurrentPropId() const;

  /**
   * Whether the pass currently being recorded is the translucent one. A prop
   * with both opaque and translucent geometry is asked to render in both passes,
   * so a mapper that draws all of its geometry each time needs this to avoid
   * appending every translucent fragment twice.
   */
  vtkGetMacro(RecordingTranslucentPass, bool);

  /**
   * Returns true when the renderer draws shadows in this frame: UseShadows is on, or a render pass
   * asked for shadow maps, a light casts shadows and a prop occludes it. The bind group of the
   * renderer then has the shadow maps, and a mapper that binds pipelines of its own can read them
   * as the surface shaders do. It is known once the renderer has configured its shadows, which it
   * does before it asks its props to synchronize their device resources.
   */
  bool HasShadows() const;

  /**
   * Ask for \a prop to be rendered again in the `RenderPostRasterization` stage, after the main
   * rasterization pass has been flushed to the device.
   *
   * Mappers call this from the `RecordingCommands` stage when they cannot record into the main
   * render pass, either because they draw with a compute shader or because they need to sample an
   * attachment of that pass, the depth buffer for instance. The render window owns a command
   * encoder for the duration of the post rasterization stage, so such a mapper may open its own
   * render pass with vtkWebGPURenderWindow::NewRenderPass().
   */
  void AddPostRasterizationProp(vtkProp3D* prop);

  /**
   * Forces the renderer to re-record draw commands into a render bundle.
   *
   * @note This does not use vtkSetMacro because the actor MTime should not be affected when a
   * render bundle is invalidated.
   *
   * @note This method is invoked under different circumstances when the render bundle needs to be
   * invalidated and re-recorded.
   * 1. When the mapper deems that the draw commands need to be re-recorded.
   * 2. When the set of visible props has changed since last frame. This is checked in
   * UpdateBuffers() with VisiblePropSetChanged().
   * 3. When the number of lights has changed, also checked in UpdateBuffers().
   *
   * It is tempting to only check whether the number of visible props has changed, but that is
   * insufficient.
   * | Scenario | Count-only check | Visible prop list check |
   * |----------|------------------|-------------------------|
   * | Actor hidden (count decreases) | Catches it | Catches it |
   * | Actor shown (count increases) | Catches it | Catches it |
   * | Actor A hidden + Actor B shown (count unchanged) | Misses it | Catches it |
   * | Props reordered | Misses it | Catches it, harmlessly |
   *
   */
  void InvalidateBundle();

  /**
   * Get whether the render bundle associated with this actor must be reset by the renderer.
   */
  vtkGetMacro(RebuildRenderBundle, bool);

  ///@{
  /**
   * Image-space LIC of what this renderer's Slang hooks wrote into the ids target, run
   * by the window after each render (see vtkWebGPUSurfaceLIC). None by default.
   */
  vtkSetSmartPointerMacro(SurfaceLIC, vtkWebGPUSurfaceLIC);
  vtkGetSmartPointerMacro(SurfaceLIC, vtkWebGPUSurfaceLIC);
  ///@}

protected:
  vtkSmartPointer<vtkWebGPUSurfaceLIC> SurfaceLIC;
  vtkWebGPURenderer();
  ~vtkWebGPURenderer() override;

  /**
   * Request mappers to run the vtkAlgorithm pipeline (if needed)
   * and consequently update device buffers corresponding to shader module bindings.
   * Ex: positions, colors, normals, indices
   * Request mappers to bind descriptor sets (bind groups) and encode draw commands.
   */
  int UpdateOpaquePolygonalGeometry() override;
  int UpdateTranslucentPolygonalGeometry() override;

private:
  friend class vtkWebGPUComputeOcclusionCuller;
  // For the mapper to access 'AddPostRasterizationActor'
  friend class vtkWebGPUComputePointCloudMapper;
  // For render window accessing PostRenderComputePipelines()
  friend class vtkWebGPURenderWindow;
  // For the actor to access RenderBundleBuildTime
  friend class vtkWebGPUActor;
  // For the mapper to query 'HasImageBasedLighting' and DeviceResourcesSyncTime
  friend class vtkWebGPUPolyDataMapper;
  // Draws the shadow maps with the props and the scene bind group of the renderer.
  friend class vtkWebGPUShadowMaps;
  // Request the shadow maps while the passes are configured.
  friend class vtkWebGPUShadowMapBakerPass;
  friend class vtkWebGPUShadowMapPass;

  /**
   * Returns true when the image based lighting textures are ready to be bound.
   */
  bool HasImageBasedLighting() const { return this->ImageBasedLightingReady; }

  /**
   * See GetCurrentPropId().
   */
  static constexpr vtkTypeUInt32 NoPropId = 0xFFFFFFFFu;
  vtkTypeUInt32 CurrentPropId = NoPropId;
  // Where GetCurrentPropId() last found the prop a vtkRenderPass named. A pass names the props in
  // the order of the list, so the next one is usually there or one further.
  mutable std::size_t LastNamedProp = 0;

  /**
   * Draw shadow maps of the given resolution in this frame, as UseShadows does. A render pass
   * calls it while the passes are configured; the largest resolution requested wins.
   */
  void RequestShadowMaps(int resolution)
  {
    this->RequestedShadowMapResolution = std::max(this->RequestedShadowMapResolution, resolution);
  }

  vtkWebGPURenderer(const vtkWebGPURenderer&) = delete;
  void operator=(const vtkWebGPURenderer&) = delete;

  // Setup scene and actor bindgroups. Actor has dynamic offsets.
  void SetupBindGroupLayouts();
  void CreateBuffers();
  void SetupSceneBindGroup();
  /**
   * Create a scene bind group that takes the scene transforms from the given buffer. The shadow
   * maps cannot be bound while they are drawn. The returned handle is owned by the caller.
   */
  WGPUBindGroup CreateSceneBindGroup(WGPUBuffer sceneTransforms, bool drawingShadowMaps);

  void BeginRecording();
  void EndRecording();

  std::size_t WriteLightsBuffer(std::size_t offset = 0);
  std::size_t WriteSceneTransformsBuffer(std::size_t offset = 0);
  void WriteIBLUniformBuffer();
  void UpdateEnvironmentMap();
  void ConfigurePasses();
  bool RecordBackground();
  ///@{
  /**
   * Draw the blurred background with RecordBackground(), and keep it under the geometry of this
   * frame until EndKeepingBackground().
   */
  void BeginKeepingBackground();
  void EndKeepingBackground();
  ///@}
  void ResolveImageProcessingStages(const std::vector<vtkWebGPUImageProcessingStage*>& stages,
    WGPUTextureView destination, WGPUTextureFormat destinationFormat);

  /**
   * Sets the device and adapter of the render window of this renderer to the given pipeline
   */
  void InitComputePipeline(vtkSmartPointer<vtkWebGPUComputePipeline> pipeline);

  /// @{
  /**
   * Dispatches the compute pipelines attached to this renderer in the order they were added by
   * AddPreRenderComputePipeline() / AddPostRenderComputePipeline().
   *
   * This function only dispatches the compute pipelines that were given by the user to execute
   * before/after the rendering pass
   */
  void PreRenderComputePipelines();
  void PostRenderComputePipelines();
  /// @}

  /**
   * Renders actors contained in the PostRasterizationActors vector after the pass that rasterizes
   * the other actors of this renderer. This is mainly useful when some actors are rendered with
   * compute shaders (through compute pipelines) because compute shaders that write to the
   * framebuffer of the render window cannot be interleaved with rasterization pipeline render
   * commands (in-between BeginEncoding() and EndEncoding() calls).
   *
   * This method is called by the render window after the rasterization render pass has been flushed
   * to the device to make sure that all resources are up to date (depth buffer, frame buffer)
   */
  void PostRasterizationRender();

  bool GetFXAAViewport(int origin[2], int size[2]);
  bool ShouldApplyFXAA();
  // Whether the renderer draws its overlay props and volumes into the render window once the rest
  // of the frame has been drawn: FXAA filters that frame, and the SSAO of UseSSAO occludes it by
  // the depth of the geometry, neither of which applies to the overlays.
  bool ShouldDeferOverlayProps();
  void ApplyFXAA();
  void RenderDeferredProps();

  /**
   * Whether a renderer of the window is drawn after this one in a frame: on a higher layer, or
   * later on the same layer.
   */
  bool IsFollowedByAnotherRenderer();

  /**
   * Flush the commands recorded so far and render this renderer's post rasterization props now,
   * before the renderers drawn after it, rather than once every renderer has drawn.
   */
  void RenderPostRasterizationNow();

  /**
   * Whether RenderPostRasterizationNow() has dispatched the post render compute pipelines of this
   * frame, so that the render window's call does not dispatch them again.
   */
  bool PostRenderComputePipelinesDispatched = false;

  /**
   * Compute pipelines (post and pre render) that have been setup and that will be dispatched
   * by the renderer before the rendering passes
   */
  std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>> SetupPreRenderComputePipelines;
  std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>> SetupPostRenderComputePipelines;

  /**
   * Compute pipelines (post and pre render) that have yet to be setup
   */
  std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>> NotSetupPreRenderComputePipelines;
  std::vector<vtkSmartPointer<vtkWebGPUComputePipeline>> NotSetupPostRenderComputePipelines;

  /**
   * Props that will be rendered by PostRasterizationRender() after the main rasterization pass.
   * Props are added to this list when the Render() method of a prop is called but the mapper of
   * this prop determines that it needs to be rendered after the rasterization pass. The mapper
   * will then add the prop to this list of the renderer so that the renderer can render the prop
   * after the rasterization pass.
   */
  std::vector<vtkProp3D*> PostRasterizationProps;

  // The props whose overlays, and volumes when Volumes is set, RenderDeferredProps() draws.
  struct DeferredProp
  {
    vtkSmartPointer<vtkProp> Prop;
    bool Volumes;
  };
  std::vector<DeferredProp> DeferredProps;
  bool DeferOverlayProps = false;
  // Whether FXAA applies to this frame, decided with DeferOverlayProps in UpdateBuffers(), before a
  // culler may have emptied PropArray.
  bool ApplyFXAAToFrame = false;
  // Whether the last recording was the one EncodePropListRenderCommand() makes for a culler, whose
  // deferred props the recording of the rest of the frame adds to, and whether the current
  // recording adds to them.
  bool KeepDeferredProps = false;
  bool MergeDeferredProps = false;
  // The props in the order a culler gave them before EncodePropListRenderCommand() split them
  // between the two recordings, so that their overlays keep that order.
  std::vector<vtkProp*> PropOrderBeforeSplit;
  std::unique_ptr<vtkWebGPUFXAAFilter> FXAAFilter;

  /**
   * Encodes a render command for rendering the given props
   */
  WGPUCommandBuffer EncodePropListRenderCommand(vtkProp** propList, int listLength);

  /**
   * Records commands into a render pass encoder.
   * This method records commands which draw the background texture/clear color
   * and commands which render all the props contained in this renderer.
   */
  void RecordRenderCommands();

  /**
   * Select the background texture for the current stereo eye.
   */
  vtkWebGPUTexture* GetCurrentBackgroundTexture();

  /**
   * Draw the viewport-sized quad for a textured or gradient background.
   */
  void ClearBackground(vtkWebGPUTexture* texture);

  /**
   * Whether the render pass can clear the attachments through its load operations instead of
   * Clear() drawing a background quad. This holds when the renderer erases a flat background
   * over the whole window, so both leave the same color, ids and depth.
   */
  bool CanClearWithLoadOperations();

  WGPURenderPassEncoder WGPURenderEncoder = nullptr;
  WGPURenderBundleEncoder WGPUBundleEncoder = nullptr;
  WGPUBuffer SceneTransformBuffer = nullptr;
  WGPUBuffer SceneLightsBuffer = nullptr;
  WGPUBuffer IBLUniformBuffer = nullptr;
  // Gradient colors/options and tile coordinates shared by textured and gradient backgrounds.
  WGPUBuffer BackgroundOptionsBuffer = nullptr;

  WGPUBindGroup SceneBindGroup = nullptr;
  WGPUBindGroupLayout SceneBindGroupLayout = nullptr;
  bool LastUseIBL = false;
  bool ImageBasedLightingReady = false;
  int PBRDebugView = PBR_DEBUG_VIEW_NONE;
  bool EnvironmentIsSRGB = false;
  std::unique_ptr<vtkWebGPUEnvironmentMap> EnvironmentMap;
  std::unique_ptr<vtkWebGPUShadowMaps> ShadowMaps;
  bool LastHasShadows = false;
  // Whether the scene bind group layout has the shadow entries.
  bool LastShadowLayout = false;
  int ShadowMapResolution = 1024;
  // Requested by the render passes of this frame, 0 when none did.
  int RequestedShadowMapResolution = 0;
  // The render pass of a shadow map that vtkWebGPUShadowMaps records, which the polydata mappers
  // draw with their pipelines for the shadow maps: the depth of the occluders, without color
  // attachments, or the light that the translucent occluders let through.
  enum class ShadowMapPass
  {
    None,
    Depth,
    Transmittance
  };
  ShadowMapPass DrawingShadowMap = ShadowMapPass::None;
  std::vector<vtkWebGPUImageProcessingStage*> ImageProcessingStages;
  // Blurs the background prop, which is only set when SkyboxBlurEnabled is true.
  vtkSmartPointer<vtkHexagonalBokehBlurPass> BackgroundPass;
  // Applies UseSSAO when the renderer has no render pass of its own.
  vtkSmartPointer<vtkSSAOPass> SSAOPass;
  std::vector<vtkWebGPUImageProcessingStage*> BackgroundImageProcessingStages;
  bool DrawingBackground = false;
  // Whether BeginKeepingBackground() drew the background, and the buffers preserved before.
  bool BackgroundRecorded = false;
  // Whether EncodePropListRenderCommand() is recording props for a culler. The frame is recorded
  // again afterwards, and its deep framebuffer and image processing stages are resolved once, from
  // that recording.
  bool EncodingPropList = false;
  // Whether the SSAO stage of UseSSAO is active, which occludes the opaque geometry only.
  bool OccludeOpaqueGeometryOnly = false;
  // The format of the target the deep framebuffer resolves into when it is not that of
  // GetColorTextureFormat().
  WGPUTextureFormat DeepFramebufferResolveFormat = WGPUTextureFormat_Undefined;
  vtkTypeBool PreserveColorBufferBeforeBackground = false;
  vtkTypeBool PreserveDepthBufferBeforeBackground = false;
  // Depth attachment of RecordBackground(), which does not use the depth of the window.
  WGPUTexture BackgroundDepthTexture = nullptr;
  WGPUTextureView BackgroundDepthView = nullptr;
  WGPUTextureFormat LastColorTextureFormat = WGPUTextureFormat_Undefined;

  bool UseDeepFramebufferTransparency = true;
  bool DeepFramebufferPopulated = false;
  bool DeepFramebufferFailed = false;
  int DeepFramebufferMaximumLayersPerPixel = 16;
  vtkSmartPointer<vtkWebGPUDeepFramebuffer> DeepFramebuffer;
  WGPUBuffer DeepFramebufferPlaceholders[3] = { nullptr, nullptr, nullptr };
  // Size of the attachments of a render pass, or zeros for the size of the render window.
  int DeepFramebufferSize[2] = { 0, 0 };

  /**
   * Composite the collected translucent fragments over the opaque image, whose depth is in
   * `depthTexture`. Draws a full-screen triangle strip into `encoder`; a no-op when
   * transparency is off.
   */
  void ResolveDeepFramebuffer(WGPURenderPassEncoder encoder, WGPUTexture depthTexture);

  std::string DeepFramebufferResolveKey;
  WGPUBindGroupLayout DeepFramebufferResolveBindGroupLayout = nullptr;
  WGPUBindGroup DeepFramebufferResolveBindGroup = nullptr;
  WGPUTextureView DeepFramebufferDepthView = nullptr;
  WGPUTexture DeepFramebufferDepthTexture = nullptr;

  // Render bundles enable faster rendering.
  bool UseRenderBundles = true;
  bool RebuildRenderBundle = false;
  // the commands in bundle get reused every frame.
  WGPURenderBundle Bundle = nullptr;

  int LightingComplexity = 0;
  std::size_t NumberOfLightsUsed = 0;
  std::vector<std::size_t> LightIDs;
  std::size_t AllocatedLightsBufferSize = 0;
  std::size_t PreviousLightCount = 0;

  vtkMTimeType LightingUpdateTime;
  vtkTimeStamp LightingUploadTimestamp;

  /**
   * Whether the compute render buffers of the mappers of the actors of this renderer have already
   * been initialized or not
   */
  bool ComputeBuffersInitialized = false;

  /**
   * Indicates whether PrepareRender() was called already for this frame or not (and thus we do not
   * need to call it again).
   */
  RenderStageEnum RenderStage = RenderStageEnum::AwaitingPreparation;
  bool RecordingTranslucentPass = false;

  /**
   * Whether to clear the depth/stencil/color buffer before rendering
   */
  bool DrawBackgroundInClearPass = true;

  /**
   * List of the actors rendered last frame. Mainly used by the occlusion culler when we want to
   * render the actors that were rendered last frame in the first pass to build the z-buffer.
   * Using a set here to be able to efficiently run find operations on the list (the set) of actors
   * rendered. It makes no sense to have the same actor twice in the list anyway so a set is fine.
   */
  std::unordered_set<vtkProp*> PropsRendered;

  /**
   * Identifies the set of props that the application has made visible, without
   * regard to which of them the camera can currently see.
   *
   * The render bundle records one draw command per visible prop, so it stays
   * valid for as long as that set does. Frustum culling must not participate:
   * it changes with every camera move, and re-recording thousands of draws
   * because a handful of props left the view costs far more than the draws that
   * culling would have saved.
   */
  std::vector<vtkProp*> LastVisibleProps;

  /**
   * Scratch space for the visible props of the frame being prepared. Kept as a member so that
   * its capacity survives from frame to frame and the check does not allocate in the steady
   * state. Only meaningful inside VisiblePropSetChanged().
   */
  std::vector<vtkProp*> VisibleProps;

  /**
   * True when the set of visible props differs from the one the current bundle was recorded
   * with, and updates LastVisibleProps to the new set. Called once per frame.
   */
  bool VisiblePropSetChanged();

  /**
   * True when the previously recorded bundle is still valid for this frame, so
   * the per-prop draw recording can be skipped entirely and the bundle replayed
   * instead.
   */
  bool CanReuseRenderBundle() const
  {
    return this->UseRenderBundles && !this->RebuildRenderBundle && this->Bundle != nullptr;
  }

  /**
   * Checks if vtkProp is a vtkWebGPUActor that supports render bundles.
   * Also checks if vtkProp is a vtkActor2D attached to a vtkWebGPUPolyDataMapper2D
   * which also supports render bundles.
   */
  bool PropSupportsReusingRenderBundle(vtkProp*) const;

  /**
   * Warns, at most once in the lifetime of this renderer, that a culler the application
   * installed cannot do anything while render bundles are enabled. See the note on
   * SetUseRenderBundles().
   */
  void WarnIfCullingWithRenderBundles();

  /// Records the last time the render bundle began recording commands.
  vtkTimeStamp RenderBundleBuildTime;

  /// Records the last time props began synchronizing their device resources.
  vtkTimeStamp DeviceResourcesSyncTime;

  /// The vtkFrustumCoverageCuller that vtkRenderer's constructor installs. Not owned.
  vtkWeakPtr<vtkCuller> DefaultCuller;
  bool WarnedAboutCullingWithRenderBundles = false;

  std::string SlangBackgroundError;
  std::string SlangResolveError;
};

#define vtkWebGPURenderer_OVERRIDE_ATTRIBUTES vtkWebGPURenderer::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
