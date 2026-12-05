// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkWebGPUConfiguration
 * @brief   Create a webgpu device for use in rendering and compute pipelines.
 *
 * This class creates and maintains a single WGPUInstance object. The adapter and device
 * are created off the WGPUInstance object. It also allows selection of the graphics backend
 * and the power preference of the graphics adapter.
 *
 * @sa
 * vtkWebGPURenderWindow, vtkWebGPUComputePipeline
 */

#ifndef vtkWebGPUConfiguration_h
#define vtkWebGPUConfiguration_h

#include "vtkObject.h"

#include "vtkCommand.h"               // for vtkCommand
#include "vtkLogger.h"                // for vtkLogger::Verbosity enum
#include "vtkRenderingWebGPUModule.h" // for export macro
#include "vtkWrappingHints.h"         // For VTK_MARSHALAUTO
#include "vtk_wgpu.h"                 // for webgpu C API

#include <memory> // for unique_ptr

VTK_ABI_NAMESPACE_BEGIN

class vtkWebGPURenderWindow;
class vtkWebGPUComputePipeline;
class vtkWebGPUConfigurationInternals;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUConfiguration : public vtkObject
{
public:
  static vtkWebGPUConfiguration* New();
  vtkTypeMacro(vtkWebGPUConfiguration, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * These enums have a one-one correspondence with the webgpu enums.
   * They are here so that wrapped languages can make use of them.
   */
  enum class PowerPreferenceType
  {
    Undefined,
    LowPower,
    HighPerformance
  };

  enum class BackendType
  {
    Undefined,
    Null,
    WebGPU,
    D3D11,
    D3D12,
    Metal,
    Vulkan,
    OpenGL,
    OpenGLES
  };

  ///@{
  /**
   * Set/Get the power preference of the graphics adapter.
   * Available options are:
   * - `Undefined`
   * - `LowPower`
   * - `HighPerformance`.
   * The default value is `HighPerformance`.
   */
  vtkSetEnumMacro(PowerPreference, PowerPreferenceType);
  vtkGetEnumMacro(PowerPreference, PowerPreferenceType);
  ///@}

  ///@{
  /**
   * Set/Get the graphics backend to use from the graphics adapter.
   * Available options are:
   * - `Undefined`
   * - `Null`
   * - `WebGPU`
   * - `D3D11`
   * - `D3D12`
   * - `Metal`
   * - `Vulkan`
   * - `OpenGL`
   * - `OpenGLES`
   * The default value is determined at runtime based on the operating system. The environment
   * variable `VTK_WEBGPU_BACKEND` overrides that default; its value is one of the names above,
   * in any case (for example `vulkan`).
   */
  vtkSetEnumMacro(Backend, BackendType);
  vtkGetEnumMacro(Backend, BackendType);
  ///@}

  ///@{
  /**
   * Set/Get whether to request the WebGPU implementation's fallback adapter, a software
   * rasterizer, instead of a hardware one. With Dawn this is SwiftShader, on the `Vulkan`
   * backend; useful on machines without a GPU and for testing. The request fails when the
   * selected backend offers no fallback adapter.
   * The default value is false. The environment variable `VTK_WEBGPU_FORCE_FALLBACK_ADAPTER`
   * set to `1`, `on`, `true` or `yes` makes the default true, and `0`, `off`, `false` or `no`
   * keeps it false. Any other value warns and keeps the default.
   */
  vtkSetMacro(ForceFallbackAdapter, bool);
  vtkGetMacro(ForceFallbackAdapter, bool);
  vtkBooleanMacro(ForceFallbackAdapter, bool);
  ///@}

  ///@{
  /**
   * Set/Get the timeout. It represents the number of milliseconds
   * to wait for device initialization.
   * Due to the asynchronous nature of WebGPU adapter and device requests,
   * the `Initialize()` method repeatedly processes pending events
   * in the WebGPU instance until the device is ready. Use this timeout to prevent
   * hangs because of the infinite loop.
   */
  vtkSetMacro(Timeout, double);
  vtkGetMacro(Timeout, double);
  ///@}

  /**
   * Use this method to customize the default value for Timeout.
   */
  static void SetDefaultTimeout(double);

  /**
   * Get the backend in use. This is useful to know when the `Backend` is set to `Undefined`.
   * When the `Backend` is set to `Undefined`, the webgpu implementation library (ex: dawn,
   * wgpu-native) automatically select the best supported graphics backend. Usually, this is Metal
   * on Apple hardware, Vulkan on Linux/Android and D3D12 on Windows.
   */
  BackendType GetBackendInUse();

  /**
   * Convenient function returns a string representation of the currently used backend.
   */
  std::string GetBackendInUseAsString();

  ///@{
  /**
   * Get handles of the WGPU adapter/device/instance.
   */
  WGPUAdapter GetAdapter();
  WGPUDevice GetDevice();
  WGPUInstance GetInstance();
  ///@}

  /**
   * Returns whether the device in use supports `feature`.
   *
   * VTK requests optional WebGPU features only when the adapter advertises them, so a feature
   * VTK would like to use is not guaranteed to be present. Call this before relying on one and
   * provide a fallback when it returns false. Returns false when no device is ready yet.
   */
  bool HasFeature(WGPUFeatureName feature);

  /**
   * Ask for an optional device feature on top of the ones VTK requests itself.
   *
   * Every requested feature that the adapter supports is enabled when the device is created;
   * HasFeature() tells afterwards which ones were. A request made once the device exists applies
   * to the next device this configuration creates. This lets code that hands the device's
   * resources to other graphics APIs, which needs implementation-specific features, opt in.
   */
  void RequestFeature(WGPUFeatureName feature);

  /**
   * Initializes the class.
   * 1. This method creates a `WGPUInstance`.
   *    If a `WGPUInstance` was already created by a previous call to `Initialize`
   *    without a `Finalize` from another instance of `vtkWebGPUConfiguration` then this method
   *    adds a reference to the existing `WGPUInstance`.
   * 2. After a `WGPUInstance` is available, it requests a `WGPUAdapter`
   *    with the specified `Backend` and `PowerPreference`.
   * 3. Finally, it requests a `WGPUDevice` from the `WGPUAdapter`.
   *
   * NOTE: This method blocks until a device is ready. Due to the asynchronous nature of the WebGPU
   *       API, we must block by processing webgpu events until the device is ready because VTK
   *       right now does not have a concept of an event loop. You can specify a timeout in
   *       milliseconds by calling SetTimeout().
   * @sa SetTimeout(), GetTimeout()
   */
  VTK_MAYSUSPEND
  bool Initialize();

  /**
   * Destroys the WebGPU device and adapter without releasing the shared instance.
   * Use this when you need to perform platform-specific cleanup (e.g., closing an X11
   * Display connection) between device destruction and instance release. After calling
   * this, call Finalize() to release the instance.
   */
  void FinalizeDevice();

  /**
   * Finalizes the class.
   * This method destroys the device, adapter (via FinalizeDevice() if not already called) and
   * releases the reference to `WGPUInstance`.
   *
   * On X11, callers with a Display connection to manage (e.g. vtkWebGPURenderWindow) must call
   * FinalizeDevice() and close the Display *before* calling this method, to work around an
   * NVIDIA Vulkan driver bug where GLX extension initialization is deferred until device
   * destruction: the driver registers Display close handlers during that deferred
   * initialization, so closing the Display before the device/adapter are destroyed causes those
   * handlers to touch freed memory. Destroying the device first (FinalizeDevice()) while keeping
   * the instance - and therefore the ICD shared library - loaded, then closing the Display, then
   * calling Finalize() to release the instance, avoids the crash.
   *
   * @sa FinalizeDevice(), vtkWebGPURenderWindow::Finalize()
   */
  void Finalize();

  /**
   * Process events on the `WGPUInstance`.
   *
   * NOTE: In WebAssembly, this method needs the application to be compiled with `-sASYNCIFY=1` or
   *       `-sJSPI=1` for `emscripten_sleep` to yield to the browsers run loop for processing
   *       webgpu callbacks.
   */
  VTK_MAYSUSPEND
  void ProcessEvents();

  ///@{
  /**
   * Tracks the number of in-flight asynchronous buffer map (readback) operations. Readback
   * callbacks fire during ProcessEvents() and complete slightly after the queue work they depend
   * on. Callers that need the readback results available (e.g. a compute pipeline's Update())
   * should keep calling ProcessEvents() while GetActiveBufferMapCount() > 0, otherwise the map
   * callbacks may not have run yet and the readback destinations will hold stale data.
   */
  void IncrementActiveBufferMapCount() { ++this->ActiveBufferMapCount; }
  void DecrementActiveBufferMapCount() { --this->ActiveBufferMapCount; }
  int GetActiveBufferMapCount() const { return this->ActiveBufferMapCount; }
  ///@}

  /**
   * Adjusts a given value to the nearest multiple of the specified alignment.
   * It is useful for ensuring that memory addresses or other data sizes adhere to
   * alignment requirements in webgpu, which can be critical for performance and correctness
   * of shaders.
   */
  static std::size_t Align(std::size_t value, std::size_t alignment);

  enum
  {
    AdapterRequestCompletedEvent = vtkCommand::UserEvent,
    DeviceRequestCompletedEvent,
  };

  /**
   * Print information of webgpu adapter and device to the output string.
   */
  std::string ReportCapabilities();
  static std::string DeviceNotReadyMessage();

  /**
   * Get the PCI vendor ID of the adapter and the system PCI ID of the device.
   * The Vendor ID can be looked up in https://pcisig.com/membership/member-companies
   * The Device ID will match output of `lspci` or the hardware Ids property of the GPU in Windows
   * device manager
   */
  std::uint32_t GetAdapterVendorID();
  std::uint32_t GetAdapterDeviceID();

  ///@{
  /**
   * Checks whether a particular vendor's GPU is in use.
   * These methods are useful if you want to detect the GPU platform and skip running a test
   * or warn the user that the GPU may not be supported that well by your application.
   * Internally, these methods look at the VendorID.
   * A more robust detection mechanism can be built to parse it from an external json file
   * like https://dawn.googlesource.com/dawn/+/refs/heads/main/src/dawn/gpu_info.json
   */
  bool IsAMDGPUInUse();
  bool IsAppleGPUInUse();
  bool IsARMGPUInUse();
  bool IsBroadcomGPUInUse();
  bool IsIntelGPUInUse();
  bool IsMesaGPUInUse();
  bool IsMicrosoftGPUInUse();
  bool IsNVIDIAGPUInUse();
  bool IsSamsungGPUInUse();
  ///@}

  /**
   * Take over `buffer`'s reference and release it once control has returned from
   * the WebGPU implementation, at the end of the next ProcessEvents().
   *
   * Dawn runs buffer map callbacks while holding a lock on the buffer, but the
   * scoped lock does not hold a reference to it. Dropping the last reference to
   * a mapped buffer from inside its own map callback therefore destroys the
   * buffer - and the lock - before the implementation is finished unlocking it.
   * Map callbacks must hand their reference here instead of releasing it.
   */
  void DeferBufferRelease(WGPUBuffer buffer);

  ///@{
  /**
   * Convenient methods used to create webgpu buffers. This method also logs memory information
   * which is useful to audit GPU memory usage. It avoids creating buffers larger
   * than supported by the device.
   */
  WGPUBuffer CreateBuffer(std::uint64_t sizeBytes, WGPUBufferUsage usage,
    bool mappedAtCreation = false, const char* label = nullptr);
  WGPUBuffer CreateBuffer(const WGPUBufferDescriptor& bufferDescriptor);
  ///@}

  /**
   * Convenient method used to write data into an existing buffer. This method also logs memory
   * information which is useful to audit GPU memory usage.
   */
  void WriteBuffer(WGPUBuffer buffer, std::uint64_t offset, const void* data, std::size_t sizeBytes,
    const char* description = nullptr);

  ///@{
  /**
   * Creates a WebGPU texture with the given device and returns it.
   */
  WGPUTexture CreateTexture(WGPUExtent3D extents, WGPUTextureDimension dimension,
    WGPUTextureFormat format, WGPUTextureUsage usage, int mipLevelCount = 1,
    const char* label = nullptr);
  WGPUTexture CreateTexture(const WGPUTextureDescriptor& textureDescriptor);
  ///@}

  /**
   * Creates a texture view of a texture
   */
  WGPUTextureView CreateView(WGPUTexture texture, WGPUTextureViewDimension dimension,
    WGPUTextureAspect aspect, WGPUTextureFormat format, int baseMipLevel, int mipLevelCount,
    const char* label = nullptr);
  WGPUTextureView CreateView(WGPUTexture texture, const WGPUTextureViewDescriptor& viewDescriptor);

  /**
   * Upload byteSize of data from the data pointer to the given texture,
   * assuming `bytesPerRow` bytes of data per row in the texture.
   */
  void WriteTexture(WGPUTexture texture, uint32_t bytesPerRow, uint32_t byteSize, const void* data,
    uint32_t srcOffset = 0, WGPUOrigin3D dstOffset = { 0, 0, 0 }, uint32_t dstMipLevel = 0,
    const char* description = nullptr);

  ///@{
  /**
   * Set/Get the log verbosity of messages that are emitted when data is uploaded to GPU memory.
   * The GetGPUMemoryLogVerbosity looks up system environment for `VTK_WEBGPU_MEMORY_LOG_VERBOSITY`
   * that shall be used to set initial logger verbosity. The default value
   * is TRACE.
   *
   * Accepted string values are OFF, ERROR, WARNING, INFO, TRACE, MAX, INVALID or ASCII
   * representation for an integer in the range [-9,9].
   *
   * @note This method internally uses vtkLogger::ConvertToVerbosity(const char*).
   */
  void SetGPUMemoryLogVerbosity(vtkLogger::Verbosity verbosity);
  vtkLogger::Verbosity GetGPUMemoryLogVerbosity();
  ///@}

  /**
   * This method prints the information corresponding to all active WGPUBuffer and WGPUTexture
   * objects to the log with verbosity specified by GetGPUMemoryLogVerbosity().
   * With Dawn, this interfaces directly into Dawn's memory statistics API for accurate
   * information about active objects.
   */
  void DumpMemoryStatistics();

protected:
  vtkWebGPUConfiguration();
  ~vtkWebGPUConfiguration() override;

private:
  vtkWebGPUConfiguration(const vtkWebGPUConfiguration&) = delete;
  void operator=(const vtkWebGPUConfiguration&) = delete;

  friend class vtkWebGPUConfigurationInternals;
  std::unique_ptr<vtkWebGPUConfigurationInternals> Internals;

  // Number of in-flight asynchronous buffer map (readback) operations. See
  // IncrementActiveBufferMapCount().
  int ActiveBufferMapCount = 0;

  PowerPreferenceType PowerPreference = PowerPreferenceType::HighPerformance;
  // Initialized in constructor at runtime based on the operating system.
  BackendType Backend;
  bool ForceFallbackAdapter = false;
  // In milliseconds
  double Timeout;

  vtkLogger::Verbosity GPUMemoryLogVerbosity = vtkLogger::VERBOSITY_INVALID;
  // Tracks whether AddInstanceRef() was called so Finalize() can release it
  // even after FinalizeDevice() has already set DeviceReady=false.
  bool InstanceRefHeld = false;
};

VTK_ABI_NAMESPACE_END

#endif
