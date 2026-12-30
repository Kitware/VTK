// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPURenderWindow
 * @brief   WebGPU rendering window
 *
 * vtkWebGPURenderWindow is a concrete implementation of the abstract class
 * vtkRenderWindow. vtkWebGPURenderer interfaces to the WebGPU graphics
 * library. Application programmers should normally use vtkRenderWindow
 * instead of the WebGPU specific version.
 */

#ifndef vtkWebGPURenderWindow_h
#define vtkWebGPURenderWindow_h

#include "vtkRenderWindow.h"

#include "vtkRenderingWebGPUModule.h"      // for export macro
#include "vtkWebGPUComputePipeline.h"      // for the compute pipelines of this render window
#include "vtkWebGPUComputeRenderTexture.h" // for compute render textures
#include "vtkWebGPURenderPipelineCache.h"  // for vtkWebGPURenderPipelineCache
#include "vtkWebGPURenderTextureCache.h"   // for texture cache
#include "vtkWebGPUShaderDatabase.h"       // for shader database
#include "vtkWrappingHints.h"              // For VTK_MARSHALAUTO
#include "vtk_wgpu.h"                      // for webgpu C API

VTK_ABI_NAMESPACE_BEGIN

class vtkOverrideAttribute;
class vtkWebGPUComputeOcclusionCuller;
class vtkWebGPUConfiguration;
class vtkWebGPUSharedTexture;
class vtkWebGPUTextureCache;
class vtkImageData;
class vtkTypeUInt32Array;
class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPURenderWindow : public vtkRenderWindow
{
public:
  /**
   * Instantiate the class.
   */
  static vtkWebGPURenderWindow* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPURenderWindow, vtkRenderWindow);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Create a not-off-screen window.
   */
  virtual void CreateAWindow();

  /**
   * Destroy a not-off-screen window.
   */
  virtual void DestroyWindow();

  /**
   * Creates the WebGPU context, swapchain, depth buffer, color attachment, ...
   *
   * A call to this function is necessary if a WebGPU Compute class is going to use resources of the
   * render window or its renderers (or resources of the renderers, mappers for example).
   * This is because the resources of the render window are only made available when Initialize() is
   * called.
   *
   * For example, a vtkWebGPUOcclusionCuller (which uses textures of the render window to do the
   * culling) cannot be setup without these resources being available, hence the need for the
   * Initialize() call.
   */
  void Initialize() override;

  /**
   * Call DestroyWindow.
   *
   * On X11, this performs a specific cleanup ordering to work around an NVIDIA Vulkan
   * driver bug where GLX extension initialization is deferred until device destruction,
   * causing the driver to touch a freed Display connection if the Display is closed too
   * early:
   *   1. DestroyWindow()                    - destroy the X11 window; Display stays open.
   *   2. vtkWebGPUConfiguration::FinalizeDevice() - destroy the Vulkan device/adapter while
   *      keeping the shared WGPUInstance alive, so the ICD shared library remains loaded.
   *   3. Close the X11 Display connection while the ICD is still resident in memory.
   *   4. vtkWebGPUConfiguration::Finalize()  - release the WGPUInstance, which unloads the
   *      ICD now that the Display is already closed.
   *
   * @sa vtkWebGPUConfiguration::FinalizeDevice(), vtkWebGPUConfiguration::Finalize(),
   *     WGPUFinalize()
   */
  void Finalize() override;

  void Start() override;

  ///@{
  /**
   * Set the size of the window in pixels. A size set while a frame is being rendered
   * (possible when the frame suspends on an asynchronous WebGPU call) is deferred to the
   * next Render() call. Until then, GetSize() continues to report the current size,
   * so the viewport and scissor match the attachments used by the frame in flight.
   */
  void SetSize(int width, int height) override;
  void SetSize(int a[2]) override { this->SetSize(a[0], a[1]); }
  ///@}

  /**
   * Update the system, if needed, at end of render process
   */
  void End() override;

  /**
   * Handle opengl specific code and calls superclass
   */
  void Render() override;

  /**
   * Render and check all active deep framebuffers. Render at most maxFrames
   * times (1-16), retrying pool overflow when automatic growth has room. Returns false on
   * allocation/readback failure or any remaining pool, layer or traversal loss.
   * This blocks for GPU feedback; ordinary Render() remains asynchronous.
   * For capture, call this first and set vtkWindowToImageFilter::ShouldRerenderOff().
   * Stereo rendering and reentrant calls are not supported by this checked path.
   */
  VTK_MAYSUSPEND bool RenderWithCheckedDeepFramebuffer(int maxFrames = 4);

  /**
   * Prepare or release the resources needed to composite stereo eye images.
   */
  void StereoUpdate() override;

  /**
   * Complete and submit the left eye before preparing the right eye, and forward
   * renderer midpoint callbacks. Single-eye types only forward the callbacks.
   */
  void StereoMidpoint() override;

  /**
   * Complete the right eye and compose supported stereo modes on the GPU.
   */
  void StereoRenderComplete() override;

  /**
   * Submit the frame and, with a surface, present it. Then invoke
   * vtkCommand::WindowFrameEvent, as vtkGenericOpenGLRenderWindow does, so that
   * an application showing the offscreen image elsewhere knows when it changed.
   * That includes an image drawn with SetRGBACharPixelData() followed by
   * Frame(), as interactor styles draw rubber bands, with no render around it.
   */
  void Frame() override;

  const char* GetRenderingBackend() override;

  /**
   * Get the generic context pointer. This is just the WebGPU device pointer.
   */
  void* GetGenericContext() override;

  ///@{
  /**
   * Set/Get the pixel data of an image, transmitted as RGBRGB...
   * front in this context indicates that the read should come from the
   * display buffer versus the render buffer
   */
  unsigned char* GetPixelData(int x, int y, int x2, int y2, int front, int right) override;
  int GetPixelData(
    int x, int y, int x2, int y2, int front, vtkUnsignedCharArray* data, int right) override;
  int SetPixelData(
    int x, int y, int x2, int y2, unsigned char* data, int front, int right) override;
  int SetPixelData(
    int x, int y, int x2, int y2, vtkUnsignedCharArray* data, int front, int right) override;
  ///@}

  ///@{
  /**
   * Set/Get the pixel data of an image, transmitted as RGBARGBA...
   */
  float* GetRGBAPixelData(int x, int y, int x2, int y2, int front, int right = 0) override;
  int GetRGBAPixelData(
    int x, int y, int x2, int y2, int front, vtkFloatArray* data, int right = 0) override;
  int SetRGBAPixelData(
    int x, int y, int x2, int y2, float* data, int front, int blend = 0, int right = 0) override;
  int SetRGBAPixelData(int x, int y, int x2, int y2, vtkFloatArray* data, int front, int blend = 0,
    int right = 0) override;
  void ReleaseRGBAPixelData(float* data) override;
  unsigned char* GetRGBACharPixelData(
    int x, int y, int x2, int y2, int front, int right = 0) override;
  int GetRGBACharPixelData(
    int x, int y, int x2, int y2, int front, vtkUnsignedCharArray* data, int right = 0) override;
  int SetRGBACharPixelData(int x, int y, int x2, int y2, unsigned char* data, int front,
    int blend = 0, int right = 0) override;
  int SetRGBACharPixelData(int x, int y, int x2, int y2, vtkUnsignedCharArray* data, int front,
    int blend = 0, int right = 0) override;
  ///@}

  ///@{
  /**
   * Set/Get the zbuffer data from an image
   */
  float* GetZbufferData(int x1, int y1, int x2, int y2) override;
  int GetZbufferData(int x1, int y1, int x2, int y2, float* z) override;
  int GetZbufferData(int x1, int y1, int x2, int y2, vtkFloatArray* buffer) override;
  int SetZbufferData(int x1, int y1, int x2, int y2, float* buffer) override;
  int SetZbufferData(int x1, int y1, int x2, int y2, vtkFloatArray* buffer) override;
  ///@}

  ///@{
  /**
   * Get the Ids data from the last render.
   */
  vtkTypeUInt32* GetIdsData(int x1, int y1, int x2, int y2);
  VTK_MAYSUSPEND
  void GetIdsData(int x1, int y1, int x2, int y2, vtkTypeUInt32Array* data);
  ///@}

  /**
   * Get the size of the color buffer.
   * Returns 0 if not able to determine otherwise sets R G B and A into buffer.
   */
  int GetColorBufferSizes(int* rgba) override;
  /**
   * Block the thread until work queue completes all submitted work.
   */
  void WaitForCompletion() override;

  /**
   * Does this render window support OpenGL? 0-false, 1-true
   */
  int SupportsOpenGL() override;

  /**
   * Get report of capabilities for the render window
   */
  const char* ReportCapabilities() override;

  /**
   * Initialize the render window from the information associated
   * with the currently activated OpenGL context.
   */
  bool InitializeFromCurrentContext() override;

  /**
   * Free up any graphics resources associated with this window
   * a value of NULL means the context may already be destroyed
   */
  void ReleaseGraphicsResources(vtkWindow*) override;

  ///@{
  /**
   * Set/Get the webgpu configuration instance.
   *
   * @note This property is excluded from marshalling because it describes a live
   * device/adapter; replaying it into an initialized window would tear down and
   * recreate the device.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  VTK_MAYSUSPEND
  void SetWGPUConfiguration(vtkWebGPUConfiguration* config);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkGetSmartPointerMacro(WGPUConfiguration, vtkWebGPUConfiguration);
  ///@}

  /**
   * Get a database of all WebGPU shader source codes in VTK.
   * You can extend the database with custom source code through the
   * vtkWebGPUShaderDatabase::AddShaderSource API.
   */
  vtkGetNewMacro(WGPUShaderDatabase, vtkWebGPUShaderDatabase);

  /**
   * Get the pipeline cache for this renderer. Use this to minimize costly creation of identical
   * render pipelines.
   */
  vtkGetNewMacro(WGPUPipelineCache, vtkWebGPURenderPipelineCache);

  /**
   * Get the texture cache for this renderer. Use this to minimize costly creation of identical
   * render textures.
   */
  vtkGetNewMacro(WGPUTextureCache, vtkWebGPURenderTextureCache);

  /**
   * Replaces all include statements in the given source code with source code
   * corresponding to the included file from the database.
   */
  std::string PreprocessShaderSource(const std::string& source) const;

  /**
   * Create a new render pass encoder on the webgpu device.
   */
  WGPURenderPassEncoder NewRenderPass(WGPURenderPassDescriptor& descriptor);

  /**
   * Create a new render bundle encoder on the webgpu device. More performant for large number of
   * actors.
   */
  WGPURenderBundleEncoder NewRenderBundleEncoder(WGPURenderBundleEncoderDescriptor& descriptor);

  /**
   * Get the currently used command encoder. Use this to prepare draw commands which eventually
   * get submitted in `Frame()`
   */
  WGPUCommandEncoder GetCommandEncoder();

  /**
   * Initializes a new command encoder
   */
  void CreateCommandEncoder();

  /**
   * Sends a given command buffer to the device queue
   */
  void FlushCommandBuffers(vtkTypeUInt32 count, WGPUCommandBuffer* buffers);

  /**
   * Get a view of the color attachment used in the offscreen render target.
   */
  WGPUTextureView GetOffscreenColorAttachmentView();

  /**
   * Get the size in pixels of the color attachment used in the offscreen render target, which
   * holds the last image; 0 by 0 when there is none. The attachment takes the window's size at the
   * start of a render or of SetPixelData(), so after a resize it keeps the old size until then,
   * while GetActualSize() reports the new one.
   */
  void GetOffscreenColorAttachmentSize(int size[2]);

  /**
   * Get the color attachment used in the offscreen render target. Once a render has finished it
   * holds the rendered image, in GetOffscreenColorTextureFormat(), with the first row at the top.
   * It is recreated when the render window is resized. While a shared texture is attached, it is
   * that texture, which GPU commands may use only during a render.
   */
  WGPUTexture GetOffscreenColorAttachmentTexture();

  ///@{
  /**
   * Render straight into memory shared with another graphics API, such as a macOS IOSurface or a
   * DXGI shared texture, rather than copy each image there. `texture` holds memory imported for
   * this render window, of the same size, and serves as the color attachment until it is detached.
   * Render() returns once the GPU has written the image, and the other API may then read it until
   * the next Render(). Attach another texture between two renders to let the other API keep
   * reading the previous one; doing so does not carry the image over.
   *
   * Frames rendered with SwapBuffers off, as for hardware selection, leave the memory alone. A
   * render at another size detaches the texture with a warning. Finalizing the render window
   * detaches it too. Vulkan memory loses its previous contents when a render starts.
   *
   * AttachSharedTexture() returns false after reporting an error, and keeps the texture attached
   * before, if any, when `texture` cannot serve as the color attachment. The memory must allow
   * rendering, sampling and copies in both directions, and storage when a compute pipeline writes
   * into AcquireFramebufferRenderTexture().
   *
   * @sa vtkWebGPUSharedTexture
   */
  bool AttachSharedTexture(vtkWebGPUSharedTexture* texture);
  void DetachSharedTexture();
  vtkWebGPUSharedTexture* GetAttachedSharedTexture();
  ///@}

  WGPUTextureView GetHardwareSelectorAttachmentView();

  /**
   * Get a view of the depth-stencil attachment used in the offscreen render target.
   */
  WGPUTextureView GetDepthStencilView();

  /**
   * Get the depth-stencil attachment used in the offscreen render target. Mappers that run after
   * the main rasterization pass can create a depth-only view of it and sample the depth left
   * behind by the opaque geometry.
   */
  WGPUTexture GetDepthStencilTexture();

  /**
   * Get the texture format of the depth-stencil attachment.
   */
  WGPUTextureFormat GetDepthStencilFormat();

  /**
   * Whether the offscreen render target has stencil capabilities.
   */
  bool HasStencil();

  /**
   * Get the webgpu device.
   */
  WGPUDevice GetDevice();

  /**
   * Get the webgpu adapter.
   */
  WGPUAdapter GetAdapter();

  /**
   * Get the texture format preferred for the surface.
   */
  WGPUTextureFormat GetPreferredSurfaceTextureFormat();

  /**
   * Get the texture format preferred for selector IDs.
   */
  WGPUTextureFormat GetPreferredSelectorIdsTextureFormat();

  /**
   * Get the texture format of the offscreen color attachment that renderers draw into.
   *
   * Render pipelines that target the offscreen attachment must use this format. Only the
   * final color-copy pipeline, which targets the surface texture, uses the surface format.
   */
  WGPUTextureFormat GetOffscreenColorTextureFormat();

  ///@{
  /**
   * Returns a vtkWebGPUComputeRenderTexture ready to be added to a compute pipeline using
   * vtkWebGPUComputePipeline::AddRenderTexture() that "points" to the depth buffer/color texture of
   * this vtkWebGPURenderWindow.
   *
   * One or multiple texture views will also need to be created for that render texture with a call
   * to CreateRenderTextureView(). The texture view returned can then be configured (group, binding,
   * ...) and added to the render window by calling AddRenderTextureView()
   */
  vtkSmartPointer<vtkWebGPUComputeRenderTexture> AcquireDepthBufferRenderTexture();
  vtkSmartPointer<vtkWebGPUComputeRenderTexture> AcquireFramebufferRenderTexture();
  ///@}

  using TextureMapCallback =
    std::function<void(const void* mappedData, int bytesPerRow, void* userdata)>;

  enum class AttachmentTypeForVTISnapshot
  {
    ColorRGBA,
    ColorRGB,
    Depth,
    Ids,
  };
  vtkSmartPointer<vtkImageData> SaveAttachmentToVTI(AttachmentTypeForVTISnapshot type);

  /**
   * Set the interactor for the window
   */
  void SetInteractor(vtkRenderWindowInteractor*) override;

  /**
   * Ensure RenderWindow's display is opened
   */
  bool EnsureDisplay() override;

  /**
   * Get the generic display id for the window.
   */
  void* GetGenericDisplayId() override;

  ///@{
  /**
   * Set/Get a custom surface descriptor to use when creating the WebGPU surface.
   * If set, CreateSurface() will use this descriptor instead of the platform-specific
   * surface descriptor derived from the hardware window.
   * Pass nullptr to clear and revert to default behavior.
   *
   * @note This property is excluded from marshalling/serialization because it contains
   * platform-specific WebGPU surface descriptors that cannot be serialized or replayed.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  void SetCustomSurfaceDescriptor(const WGPUSurfaceDescriptor* descriptor);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  const WGPUSurfaceDescriptor* GetCustomSurfaceDescriptor() const;
  ///@}

protected:
  vtkWebGPURenderWindow();
  ~vtkWebGPURenderWindow() override;

  /**
   * Construct the window title as "Visualization Toolkit - <WindowSystem> <GraphicsBackend>"
   * Ex: "Visualization Toolkit - X11 Vulkan"
   *     "Visualization Toolkit - X11 OpenGL"
   *     "Visualization Toolkit - Cocoa Metal"
   *     "Visualization Toolkit - Cocoa OpenGL"
   *     "Visualization Toolkit - Win32 D3D12"
   */
  virtual std::string MakeDefaultWindowNameWithBackend();

  /**
   * Finish and submit the current command encoder, if any.
   */
  void SubmitCommandEncoder();

  /**
   * Submit the eye's raster passes and run its post-render compute and post-raster props.
   * Leaves a command encoder open.
   */
  void CompleteEye();

  /**
   * Return whether stereo rendering is enabled with a mode composed on the GPU.
   */
  bool IsCompositedStereo();

  /**
   * Reuse or create eye textures and compositor resources for the configured window.
   * Return false on failure, releasing partial resources so the right eye remains visible.
   * StereoUpdate() retries each frame; report an error once until allocation succeeds.
   */
  bool EnsureStereoResources();

  /**
   * Release cached eye textures, bindings, options buffer and compositor pipeline.
   * Safe to call when resources are absent or only partially initialized.
   */
  void ReleaseStereoResources();

  /**
   * Encode a copy of the completed color attachment to eye 0 (left) or 1 (right).
   * Requires stereo resources and an open command encoder after CompleteEye().
   */
  void SnapshotEye(int eye);

  /**
   * Encode composition of both eye snapshots into the window's color attachment.
   * Requires stereo resources, both snapshots and an open command encoder.
   * Update the options buffer only when stereo settings change; do not submit commands.
   */
  void ComposeStereo();

private:
  // For accessing SubmitCommandBuffer to submit custom prop render work
  friend class vtkWebGPUComputeOcclusionCuller;
  friend class vtkWebGPURenderer;
  friend class vtkWebGPUFXAAFilter;
  friend class vtkWebGPUSharedTexture;
  friend class vtkWebGPUSurfaceLIC;
  // For the mapper to query FrameStartTime
  friend class vtkWebGPUPolyDataMapper;

  vtkWebGPURenderWindow(const vtkWebGPURenderWindow&) = delete;
  void operator=(const vtkWebGPURenderWindow&) = delete;

  /**
   * Sets up the compute pipeline of the vtkWebGPURenderer of this render window so that they use
   * the same Adapter and Device as this render window
   */
  void InitializeRendererComputePipelines();

  /**
   * Submits command buffers to the device queue. This allows the execution of additional custom
   * commands by the render window.
   */
  void SubmitCommandBuffer(int count, WGPUCommandBuffer* commandBuffer);

  /**
   * Dispatches all the post-render compute pipelines of all the renderers of this render window
   */
  void PostRenderComputePipelines();

  /**
   * Renders actors of the renderers of this render window that were "deferred" to being rendered
   * after the main rasterization pass
   */
  void PostRasterizationRender();

  struct ComponentMapping
  {
    int Map[4];
    int InComponents;
    int OutComponents;
    bool Valid;
  };

  /**
   * Get the mapping of components to go from the format's layout (rgba, bgra, rgb, etc) to an
   * RGB, RGBA layout. The mapping is stored in the ComponentMapping struct, which also contains the
   * number of input and output components, as well as a boolean indicating whether the mapping is
   * valid or not (i.e. if the format has enough components to satisfy the desired layout).
   * Here is an example:
   * 1. If `format` is bgra, the mapping will be [2, 1, 0, 3] (mapping the first component of the
   * desired layout, r, to the third component of the format, b, and so on), the number of input
   * components will be 4 (rgba) and the number of output components will be 4 (bgra).
   *
   * This method only supports the following formats:
   * - RGBA8Unorm
   * - RGBA32Uint
   * - BGRA8Unorm
   */
  ComponentMapping GetComponentMapping(WGPUTextureFormat format, int desiredOutComponents);

  template <typename TOutput, typename TInput>
  struct PixelReadbackCallbackData
  {
    TOutput* OutputValues;
    uint32_t Width, Height;
    ComponentMapping Mapping;
    std::function<TOutput(TInput)> Converter;
    // Set once the mapped pixels have been copied into OutputValues. The caller
    // owns the flag and waits on it; see GetTextureDataInternal.
    bool* Mapped;
  };

  /**
   * Internal method to read back texture data from the GPU Texture object.
   *
   * The method takes in the texture to read from, the format in which to the texture must be
   * interpreted, the coordinates of the rectangle to read, the desired number of output components
   * (3 for RGB, 4 for RGBA) and an optional converter function to convert the input values (as read
   * from the texture) to the output values (as returned by the method). The method returns a
   * pointer to an array of TOutput values containing the pixel data in the desired layout (RGB,
   * RGBA) and with the desired number of components, which is allocated on the heap and should be
   * deleted by the caller. The method uses the GetComponentMapping() method to get the mapping of
   * components to go from the format's layout to the desired layout (RGB, RGBA), and then reads
   * back the texture data, applies the mapping and the converter function (if provided) and fills
   * the output array with the resulting values.
   */
  template <typename TOutput, typename TInput>
  TOutput* GetTextureDataInternal(WGPUTexture texture, WGPUTextureFormat format, int x1, int y1,
    int x2, int y2, const ComponentMapping& componentMapping,
    std::function<TOutput(TInput)> converter = nullptr);

  /**
   * Flips the y coordinate since WebGPU's texture origin is top-left, while VTK's is bottom-left.
   * The input y coordinate is expected to be in VTK's coordinate system, and the output will be in
   * WebGPU's coordinate system.
   */
  std::uint32_t FlipY(std::uint32_t y);

  /**
   * Internal method to read back texture data from the GPU Texture object. This method is used by
   * GetTextureDataInternal() and is responsible for the actual interaction with the WebGPU API to
   * read the texture data. The method takes in the texture to read from, the format in which to the
   * texture must be interpreted, the mip level and aspect of the texture to read, the coordinates
   * of the rectangle to read, as well as a callback function that will be called when the texture
   * data is available, with a pointer to the mapped data, the number of bytes per row and a user
   * data pointer that can be used to pass any additional information needed in the callback.
   */
  void ReadTextureFromGPU(WGPUTexture& wgpuTexture, WGPUTextureFormat format, std::size_t mipLevel,
    WGPUTextureAspect aspect, WGPUOrigin3D offsets, WGPUExtent3D extents,
    TextureMapCallback callback, void* userData);

  /**
   * Convenient method to read back full extent of a texture from the GPU. This calls the
   * more general ReadTextureFromGPU() method with origin = {0, 0, 0} and extents = {texture width,
   * texture height, texture depth}.
   */
  void ReadTextureFromGPU(WGPUTexture& wgpuTexture, WGPUTextureFormat format, std::size_t mipLevel,
    WGPUTextureAspect aspect, TextureMapCallback callback, void* userData);

  /**
   * Initialize the internal vtkWebGPUConfiguration object, which creates the WebGPU device and
   * adapter. This method is called in Initialize() after the window has been created. Returns true
   * if the initialization succeeded, false otherwise.
   */
  bool WGPUInit();

  /**
   * Finalize the WebGPU context by releasing all WebGPU resources and resetting the internal
   * state. Implements the cleanup sequence documented in Finalize() to work around the
   * NVIDIA X11/Vulkan driver bug (see comments in the .cxx implementation for details).
   *
   * @sa Finalize()
   */
  void WGPUFinalize();

  /**
   * Create the surface for this render window. This is necessary to be able to present rendered
   * images to the screen. The surface is created on demand when Initialize() is called, and
   * destroyed in DestroyWindow().
   */
  void CreateSurface();
  WGPUSurface CreateSurfaceFromHardwareWindow(WGPUInstance instance);

  /**
   * Configure the surface with mailbox presentation mode and the preferred texture format.
   */
  void ConfigureSurface();

  /**
   * Unconfigure the surface.
   * This is called when the render window is resized, before reconfiguring the surface with the new
   * size.
   */
  void UnconfigureSurface();

  /**
   * Whether this window renders without a surface to present to.
   *
   * True when ShowWindow is off and UseOffScreenBuffers is on, and no custom surface descriptor
   * was supplied. Such a window creates neither a hardware window nor a surface, which lets it
   * render on a machine with no display. The rendered image is read back with GetPixelData() as
   * usual - every frame is drawn into an offscreen color attachment either way, and only its
   * presentation needs a surface.
   *
   * ShowWindow off on its own keeps the window and the surface, and merely leaves the window
   * unmapped, which is what the OpenGL backend does.
   */
  bool RendersOffScreenOnly();

  /**
   * Whether frames are presented to the surface: not while the window is not shown,
   * unless the surface belongs to something outside VTK.
   */
  bool PresentsToSurface();

  ///@{
  /**
   * Create/Destroy the color attachment and its view for the offscreen render target. The color
   * attachment is used for the main color rendering of the scene, and is later copied to the
   * surface's current texture for presentation.
   */
  void CreateOffscreenColorAttachment();
  void DestroyOffscreenColorAttachment();
  ///@}

  /**
   * Whether frames go to the attached shared texture: not those with SwapBuffers off, which are not
   * shown.
   */
  bool RendersIntoSharedTexture();

  /**
   * Point ColorAttachment to the shared texture or to the window's own attachment, and update what
   * refers to it.
   */
  void SelectColorAttachment();

  ///@{
  /**
   * Commands may use the color attachment only during a frame when it is a shared texture. Outside
   * of a frame, submit them between these two when the first returns true. The contents are kept.
   */
  bool BeginColorAttachmentAccess();
  void EndColorAttachmentAccess();
  ///@}

  ///@{
  /**
   * Create/Destroy the selector IDs attachment and its view for the offscreen render target. The
   * selector IDs attachment is used to store the selector IDs of the rendered objects, which can be
   * read back to perform picking.
   */
  void CreateIdsAttachment();
  void DestroyIdsAttachment();
  ///@}

  ///@{
  /**
   * Create/Destroy the depth-stencil attachment and its view for the offscreen render target. The
   * depth-stencil attachment is used for depth testing during rendering, and can also be read back
   * or sampled from to perform operations such as picking or post-processing effects.
   */
  void CreateDepthStencilAttachment();
  void DestroyDepthStencilAttachment();
  ///@}

  ///@{
  /**
   * Create/Destroy the render pipeline used to copy the offscreen color attachment to the surface's
   * current texture for presentation.
   */
  void CreateColorCopyPipeline();
  void DestroyColorCopyPipeline();
  ///@}

  /**
   * Recreate the render textures of this render window. This is necessary when the render window is
   * resized, since the size of the render textures must match the size of the surface's current
   * texture for presentation.
   */
  void RecreateComputeRenderTextures();

  /**
   * Render the offscreen color attachment to the surface's current texture for presentation. This
   * is done in the `Frame()` method after all rendering and post-processing is done, and involves
   * using the color copy render pipeline to copy the offscreen color attachment to the surface's
   * current texture, which is then presented to the screen.
   */
  void RenderOffscreenTexture();

  /**
   * Sync the render window's properties with the hardware window.
   * WindowName, Size, and Coverable properties are synced.
   */
  virtual void SyncWithHardware();

  bool RenderTexturesSetup = false;
  bool WarnedCrystalEyes = false;
  // Set when WebGPU could not be initialized: the window does not render.
  bool WGPUUnavailable = false;

  WGPUSurface Surface = nullptr;
  WGPUTexture SurfaceTexture = nullptr;
  WGPUCommandEncoder CommandEncoder = nullptr;
  int SurfaceConfiguredSize[2];
  int PendingSize[2] = { 0, 0 };
  bool HasPendingSize = false;
  WGPUTextureFormat PreferredSurfaceTextureFormat = WGPUTextureFormat_BGRA8Unorm;
  WGPUTextureFormat PreferredSelectorIdsTextureFormat = WGPUTextureFormat_RGBA32Uint;
  WGPUTextureFormat OffscreenColorTextureFormat = WGPUTextureFormat_RGBA8Unorm;
  struct vtkWGPUDepthStencil
  {
    WGPUTexture Texture = nullptr;
    WGPUTextureView View = nullptr;
    WGPUTextureFormat Format;
    bool HasStencil;
  };
  vtkWGPUDepthStencil DepthStencilAttachment;

  struct vtkWGPUAttachment
  {
    WGPUTexture Texture = nullptr;
    WGPUTextureView View = nullptr;
    WGPUTextureFormat Format = WGPUTextureFormat_Undefined;
  };
  // The color attachment in use: one of the two below, which hold the references.
  vtkWGPUAttachment ColorAttachment;
  vtkWGPUAttachment OwnColorAttachment;
  vtkWGPUAttachment SharedColorAttachment;
  vtkSmartPointer<vtkWebGPUSharedTexture> AttachedSharedTexture;
  vtkWGPUAttachment IdsAttachment;

  struct vtkWGPUUserStagingPixelData
  {
    // Defined out of line: the members need the WGPU_*_INIT defaults, and
    // vtkWrapHierarchy cannot expand those macros.
    vtkWGPUUserStagingPixelData();
    WGPUOrigin3D Origin;
    WGPUExtent3D Extent;
    WGPUTexelCopyBufferLayout Layout;
    WGPUBuffer Buffer = nullptr; // for SetPixelData
  };
  vtkWGPUUserStagingPixelData StagingPixelData;

  struct vtkWGPUFullScreenQuad
  {
    std::string Key;
    WGPUBindGroup BindGroup = nullptr;
    bool Slang = false;
    std::string SlangError;
  };
  vtkWGPUFullScreenQuad ColorCopyRenderPipeline;

  struct vtkWGPUStereoCompositor
  {
    vtkWGPUAttachment Eyes[2];
    std::string Key;
    WGPUBindGroup BindGroup = nullptr;
    WGPUBuffer OptionsBuffer = nullptr;
    int WrittenMode = -1;
    int WrittenMask[2] = { -1, -1 };
    float WrittenSaturation = -1.0f;
    bool FailureReported = false;
  };
  vtkWGPUStereoCompositor StereoCompositing;
  bool EyeCompleted = false;
  // When the latest Render() began. All of its renderers draw from the same buffers.
  vtkTimeStamp FrameStartTime;

  vtkSmartPointer<vtkWebGPUConfiguration> WGPUConfiguration;
  vtkNew<vtkWebGPUShaderDatabase> WGPUShaderDatabase;
  vtkNew<vtkWebGPURenderPipelineCache> WGPUPipelineCache;
  vtkNew<vtkWebGPURenderTextureCache> WGPUTextureCache;

  const WGPUSurfaceDescriptor* CustomSurfaceDescriptor = nullptr;

  vtkSmartPointer<vtkWebGPUComputePipeline> DepthCopyPipeline;
  vtkSmartPointer<vtkWebGPUComputePass> DepthCopyPass;
  int DepthCopyBufferIndex = 0;
  int DepthCopyTextureIndex = 0;
  std::string SlangDepthCopyError;

  int ScreenSize[2];

  // Render textures acquired by the user on this render window. They are kept here in case the
  // render window is resized, in which case, we'll need to resize the render textures --> We need
  // access to the textures
  std::vector<vtkSmartPointer<vtkWebGPUComputeRenderTexture>> ComputeRenderTextures;
};

#define vtkWebGPURenderWindow_OVERRIDE_ATTRIBUTES vtkWebGPURenderWindow::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
