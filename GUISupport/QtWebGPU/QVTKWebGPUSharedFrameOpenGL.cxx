// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The shared frame for Qt's OpenGL backend on Linux, where Dawn runs on Vulkan. Vulkan allocates
// the memory and exports it as a file descriptor, which both Dawn and OpenGL import
// (GL_EXT_memory_object_fd). Dawn hands the image over at the end of each copy with a semaphore
// and an image layout, which OpenGL waits on (GL_EXT_semaphore_fd) before reading.
#include "QVTKWebGPUSharedFrame.h"

#include <QtGui/qtguiglobal.h>

#if QT_CONFIG(opengl)
#include "QVTKWebGPUVulkanAllocator.h"
#include "vtkNew.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPUSharedTexture.h"

#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QtDebug>
#include <rhi/qrhi.h>

#include <unistd.h>

#include <cstring>
#include <type_traits>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// From GL_EXT_memory_object, GL_EXT_memory_object_fd, GL_EXT_semaphore and GL_EXT_semaphore_fd.
constexpr GLenum GL_TEXTURE_TILING_EXT_ = 0x9580;
constexpr GLenum GL_DEDICATED_MEMORY_OBJECT_EXT_ = 0x9581;
constexpr GLenum GL_OPTIMAL_TILING_EXT_ = 0x9584;
constexpr GLenum GL_HANDLE_TYPE_OPAQUE_FD_EXT_ = 0x9586;
constexpr GLenum GL_NUM_DEVICE_UUIDS_EXT_ = 0x9596;
constexpr GLenum GL_DEVICE_UUID_EXT_ = 0x9597;
constexpr GLenum GL_DRIVER_UUID_EXT_ = 0x9598;
constexpr GLenum GL_LAYOUT_GENERAL_EXT_ = 0x958D;
constexpr GLenum GL_LAYOUT_COLOR_ATTACHMENT_EXT_ = 0x958E;
constexpr GLenum GL_LAYOUT_SHADER_READ_ONLY_EXT_ = 0x9591;
constexpr GLenum GL_LAYOUT_TRANSFER_SRC_EXT_ = 0x9592;
constexpr GLenum GL_LAYOUT_TRANSFER_DST_EXT_ = 0x9593;
constexpr GLenum GL_READ_FRAMEBUFFER_ = 0x8CA8;
constexpr GLenum GL_DRAW_FRAMEBUFFER_ = 0x8CA9;
constexpr GLenum GL_READ_FRAMEBUFFER_BINDING_ = 0x8CAA;
constexpr GLenum GL_DRAW_FRAMEBUFFER_BINDING_ = 0x8CA6;

// The OpenGL layout of an image Vulkan left in `layout`.
GLenum ToGLLayout(int layout)
{
  switch (layout)
  {
    case QVTKVulkan::VK_IMAGE_LAYOUT_GENERAL:
      return GL_LAYOUT_GENERAL_EXT_;
    case QVTKVulkan::VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
      return GL_LAYOUT_COLOR_ATTACHMENT_EXT_;
    case QVTKVulkan::VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
      return GL_LAYOUT_SHADER_READ_ONLY_EXT_;
    case QVTKVulkan::VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
      return GL_LAYOUT_TRANSFER_SRC_EXT_;
    case QVTKVulkan::VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
      return GL_LAYOUT_TRANSFER_DST_EXT_;
    default:
      return GL_NONE;
  }
}

// Clear the errors OpenGL recorded so far, so that the next check sees only new ones. A lost
// context reports an error every time, hence the bound.
void ClearGLErrors(QOpenGLFunctions* gl)
{
  for (int i = 0; i < 16 && gl->glGetError() != GL_NO_ERROR; ++i)
  {
  }
}

//------------------------------------------------------------------------------
// The OpenGL entry points of the four extensions, and the identity of the context's device.
struct GLInterop
{
  typedef void(QOPENGLF_APIENTRYP CreateMemoryObjects)(GLsizei, GLuint*);
  typedef void(QOPENGLF_APIENTRYP DeleteMemoryObjects)(GLsizei, const GLuint*);
  typedef void(QOPENGLF_APIENTRYP MemoryObjectParameteriv)(GLuint, GLenum, const GLint*);
  typedef void(QOPENGLF_APIENTRYP ImportMemoryFd)(GLuint, quint64, GLenum, GLint);
  typedef void(QOPENGLF_APIENTRYP TexStorageMem2D)(
    GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, quint64);
  typedef void(QOPENGLF_APIENTRYP GenSemaphores)(GLsizei, GLuint*);
  typedef void(QOPENGLF_APIENTRYP DeleteSemaphores)(GLsizei, const GLuint*);
  typedef void(QOPENGLF_APIENTRYP ImportSemaphoreFd)(GLuint, GLenum, GLint);
  typedef void(QOPENGLF_APIENTRYP WaitSemaphore)(
    GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);
  typedef void(QOPENGLF_APIENTRYP GetUnsignedBytev)(GLenum, GLubyte*);
  typedef void(QOPENGLF_APIENTRYP GetUnsignedBytei_v)(GLenum, GLuint, GLubyte*);

  CreateMemoryObjects glCreateMemoryObjectsEXT = nullptr;
  DeleteMemoryObjects glDeleteMemoryObjectsEXT = nullptr;
  MemoryObjectParameteriv glMemoryObjectParameterivEXT = nullptr;
  ImportMemoryFd glImportMemoryFdEXT = nullptr;
  TexStorageMem2D glTexStorageMem2DEXT = nullptr;
  GenSemaphores glGenSemaphoresEXT = nullptr;
  DeleteSemaphores glDeleteSemaphoresEXT = nullptr;
  ImportSemaphoreFd glImportSemaphoreFdEXT = nullptr;
  WaitSemaphore glWaitSemaphoreEXT = nullptr;
  GetUnsignedBytev glGetUnsignedBytevEXT = nullptr;
  GetUnsignedBytei_v glGetUnsignedBytei_vEXT = nullptr;

  // The UUIDs of the devices the context may run on, and of its driver.
  std::vector<std::vector<std::uint8_t>> DeviceUUIDs;
  std::vector<std::uint8_t> DriverUUID;

  // Resolve everything for the current context, `context`. Returns false when it lacks an
  // extension, or the framebuffer blit that copies the image (OpenGL 3, OpenGL ES 3).
  bool resolve(QOpenGLContext* context)
  {
    if (context->getProcAddress("glBlitFramebuffer") == nullptr)
    {
      return false;
    }
    for (const char* extension : { "GL_EXT_memory_object", "GL_EXT_memory_object_fd",
           "GL_EXT_semaphore", "GL_EXT_semaphore_fd" })
    {
      if (!context->hasExtension(extension))
      {
        return false;
      }
    }
    auto get = [context](auto& function, const char* name)
    {
      function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
        context->getProcAddress(name));
      return function != nullptr;
    };
    if (!get(glCreateMemoryObjectsEXT, "glCreateMemoryObjectsEXT") ||
      !get(glDeleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT") ||
      !get(glMemoryObjectParameterivEXT, "glMemoryObjectParameterivEXT") ||
      !get(glImportMemoryFdEXT, "glImportMemoryFdEXT") ||
      !get(glTexStorageMem2DEXT, "glTexStorageMem2DEXT") ||
      !get(glGenSemaphoresEXT, "glGenSemaphoresEXT") ||
      !get(glDeleteSemaphoresEXT, "glDeleteSemaphoresEXT") ||
      !get(glImportSemaphoreFdEXT, "glImportSemaphoreFdEXT") ||
      !get(glWaitSemaphoreEXT, "glWaitSemaphoreEXT") ||
      !get(glGetUnsignedBytevEXT, "glGetUnsignedBytevEXT") ||
      !get(glGetUnsignedBytei_vEXT, "glGetUnsignedBytei_vEXT"))
    {
      return false;
    }
    QOpenGLFunctions* gl = context->functions();
    ClearGLErrors(gl);
    GLint deviceCount = 0;
    gl->glGetIntegerv(GL_NUM_DEVICE_UUIDS_EXT_, &deviceCount);
    this->DeviceUUIDs.clear();
    for (GLint i = 0; i < deviceCount; ++i)
    {
      std::vector<std::uint8_t> uuid(QVTKVulkan::VulkanUUIDSize);
      this->glGetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT_, static_cast<GLuint>(i), uuid.data());
      this->DeviceUUIDs.push_back(uuid);
    }
    this->DriverUUID.assign(QVTKVulkan::VulkanUUIDSize, 0);
    this->glGetUnsignedBytevEXT(GL_DRIVER_UUID_EXT_, this->DriverUUID.data());
    return !this->DeviceUUIDs.empty() && gl->glGetError() == GL_NO_ERROR;
  }
};

using QVTKVulkan::VulkanAllocator;

void CloseFD(int& fd)
{
  if (fd >= 0)
  {
    ::close(fd);
  }
  fd = -1;
}

//------------------------------------------------------------------------------
class OpenGLSharedFrame : public QVTKWebGPUSharedFrame
{
public:
  ~OpenGLSharedFrame() override { this->release(nullptr); }

  int backend() const override { return QRhi::OpenGLES2; }

  Status copyFromRenderWindow(
    QRhi* rhi, vtkWebGPURenderWindow* renderWindow, const QSize& size) override
  {
    if (rhi->backend() != QRhi::OpenGLES2 ||
      !vtkWebGPUSharedTexture::IsOpaqueFDSupported(renderWindow) ||
      !this->checkContext(rhi, renderWindow))
    {
      return Status::Unsupported;
    }
    if (this->MemoryFD >= 0 && this->Size == size && this->Shared->CopyFromRenderWindow())
    {
      this->takeHandOver();
      return Status::Done;
    }
    // There is no memory of that size yet, or the render window's device changed since the
    // import. Share new memory.
    this->release(rhi);
    this->MemoryFD = this->Allocator.allocate(size.width(), size.height(), this->VulkanImage);
    // The render window makes every pixel opaque, as the widget is.
    this->Shared->OpaqueOn();
    if (this->MemoryFD < 0 ||
      !this->Shared->ImportOpaqueFD(renderWindow, &this->VulkanImage.CreateInfo, this->MemoryFD,
        this->VulkanImage.MemoryTypeIndex, this->VulkanImage.Size, /*dedicated=*/true) ||
      !this->Shared->CopyFromRenderWindow())
    {
      this->release(rhi);
      return Status::Failed;
    }
    this->Size = size;
    this->takeHandOver();
    return Status::Done;
  }

  Status copyToTexture(
    QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* target, QRhiResourceUpdateBatch* batch) override
  {
    if (rhi->backend() != QRhi::OpenGLES2)
    {
      batch->release();
      return Status::NeedsNewFrame;
    }
    // OpenGL only receives the image with the semaphore of a copy. Without one, the memory cannot
    // be imported into a new context: a new copy is needed.
    const bool needsImport = this->Texture == 0 || this->Context != this->contextOf(rhi);
    if (needsImport && this->SemaphoreFD < 0)
    {
      batch->release();
      return Status::NeedsNewFrame;
    }
    // The copy goes through OpenGL directly, as QRhi cannot flip it; the batch carries nothing.
    cb->resourceUpdate(batch);
    cb->beginExternal();
    QOpenGLContext* context = QOpenGLContext::currentContext();
    const bool copied = context != nullptr && (!needsImport || this->import(context)) &&
      this->blit(context, static_cast<GLuint>(target->nativeTexture().object));
    cb->endExternal();
    return copied ? Status::Done : Status::Failed;
  }

  void releaseQtResources(QRhi* rhi) override
  {
    QOpenGLContext* current =
      this->Context != nullptr && rhi != nullptr && rhi->makeThreadLocalNativeContextCurrent()
      ? QOpenGLContext::currentContext()
      : nullptr;
    this->deleteGLObjects(current);
    this->CheckedRhi = nullptr;
  }

  void release(QRhi* rhi) override
  {
    this->releaseQtResources(rhi);
    this->Shared->ReleaseResources();
    CloseFD(this->MemoryFD);
    CloseFD(this->SemaphoreFD);
    this->Allocator.free(this->VulkanImage);
    this->Size = QSize();
  }

private:
  // Forget the objects of the context the memory was imported into, deleting them when that
  // context is `current`; otherwise they go away with their context.
  void deleteGLObjects(QOpenGLContext* current)
  {
    if (current != nullptr && current == this->Context)
    {
      QOpenGLExtraFunctions* gl = this->Context->extraFunctions();
      if (this->Texture != 0)
      {
        gl->glDeleteTextures(1, &this->Texture);
      }
      if (this->MemoryObject != 0)
      {
        this->GL.glDeleteMemoryObjectsEXT(1, &this->MemoryObject);
      }
      if (this->Semaphore != 0)
      {
        this->GL.glDeleteSemaphoresEXT(1, &this->Semaphore);
      }
      if (this->Framebuffers[0] != 0)
      {
        gl->glDeleteFramebuffers(2, this->Framebuffers);
      }
    }
    this->Texture = 0;
    this->MemoryObject = 0;
    this->Semaphore = 0;
    this->Framebuffers[0] = this->Framebuffers[1] = 0;
    this->Context = nullptr;
  }

  QOpenGLContext* contextOf(QRhi* rhi) const
  {
    return rhi != nullptr && rhi->makeThreadLocalNativeContextCurrent()
      ? QOpenGLContext::currentContext()
      : nullptr;
  }

  // Whether Qt's context has the extensions and runs on the render window's GPU, and the Vulkan
  // device to allocate on is ready. Checked once per QRhi.
  bool checkContext(QRhi* rhi, vtkWebGPURenderWindow* renderWindow)
  {
    if (rhi == this->CheckedRhi)
    {
      return this->ContextIsUsable;
    }
    this->CheckedRhi = rhi;
    this->ContextIsUsable = false;
    QOpenGLContext* context = this->contextOf(rhi);
    vtkWebGPUConfiguration* configuration = renderWindow->GetWGPUConfiguration();
    if (context == nullptr || configuration == nullptr || !this->GL.resolve(context))
    {
      return false;
    }
    this->ContextIsUsable = this->Allocator.isReady() ||
      this->Allocator.createDevice(configuration->GetAdapterVendorID(),
        configuration->GetAdapterDeviceID(), this->GL.DeviceUUIDs, this->GL.DriverUUID);
    return this->ContextIsUsable;
  }

  // Keep the semaphore and layout of the copy that just completed for OpenGL.
  void takeHandOver()
  {
    CloseFD(this->SemaphoreFD);
    this->SemaphoreFD = this->Shared->TakeVkSemaphoreFD();
    this->Layout = ToGLLayout(this->Shared->GetVkImageLayout());
  }

  // Import the memory into `context`, current, as a texture.
  bool import(QOpenGLContext* context)
  {
    this->deleteGLObjects(context);
    QOpenGLExtraFunctions* gl = context->extraFunctions();
    ClearGLErrors(gl);
    const int fd = ::dup(this->MemoryFD);
    if (fd < 0)
    {
      return false;
    }
    this->Context = context;
    this->GL.glCreateMemoryObjectsEXT(1, &this->MemoryObject);
    const GLint dedicated = GL_TRUE;
    this->GL.glMemoryObjectParameterivEXT(
      this->MemoryObject, GL_DEDICATED_MEMORY_OBJECT_EXT_, &dedicated);
    // OpenGL owns the file descriptor once the import succeeds.
    this->GL.glImportMemoryFdEXT(this->MemoryObject, static_cast<quint64>(this->VulkanImage.Size),
      GL_HANDLE_TYPE_OPAQUE_FD_EXT_, fd);
    if (gl->glGetError() != GL_NO_ERROR)
    {
      ::close(fd);
      this->deleteGLObjects(context);
      return false;
    }
    gl->glGenTextures(1, &this->Texture);
    gl->glBindTexture(GL_TEXTURE_2D, this->Texture);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT_, GL_OPTIMAL_TILING_EXT_);
    this->GL.glTexStorageMem2DEXT(
      GL_TEXTURE_2D, 1, GL_RGBA8, this->Size.width(), this->Size.height(), this->MemoryObject, 0);
    gl->glBindTexture(GL_TEXTURE_2D, 0);
    gl->glGenFramebuffers(2, this->Framebuffers);
    if (gl->glGetError() != GL_NO_ERROR)
    {
      this->deleteGLObjects(context);
      return false;
    }
    return true;
  }

  // Receive the image of the last copy if not done yet, copy it into `target` upside down, as
  // OpenGL puts the bottom row first, and wait until the GPU is done reading it.
  bool blit(QOpenGLContext* context, GLuint target)
  {
    QOpenGLExtraFunctions* gl = context->extraFunctions();
    ClearGLErrors(gl);
    if (this->SemaphoreFD >= 0)
    {
      if (this->Semaphore != 0)
      {
        this->GL.glDeleteSemaphoresEXT(1, &this->Semaphore);
        this->Semaphore = 0;
      }
      this->GL.glGenSemaphoresEXT(1, &this->Semaphore);
      // OpenGL owns the file descriptor once the import succeeds.
      this->GL.glImportSemaphoreFdEXT(
        this->Semaphore, GL_HANDLE_TYPE_OPAQUE_FD_EXT_, this->SemaphoreFD);
      if (gl->glGetError() != GL_NO_ERROR)
      {
        return false;
      }
      this->SemaphoreFD = -1;
      this->GL.glWaitSemaphoreEXT(this->Semaphore, 0, nullptr, 1, &this->Texture, &this->Layout);
    }
    // A blit is clipped by the scissor test, which another user of Qt's context may have left
    // enabled; QRhi does not reset it in beginExternal().
    const GLboolean scissor = gl->glIsEnabled(GL_SCISSOR_TEST);
    gl->glDisable(GL_SCISSOR_TEST);
    GLint readBinding = 0;
    GLint drawBinding = 0;
    gl->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_, &readBinding);
    gl->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_, &drawBinding);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER_, this->Framebuffers[0]);
    gl->glFramebufferTexture2D(
      GL_READ_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, this->Texture, 0);
    gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER_, this->Framebuffers[1]);
    gl->glFramebufferTexture2D(
      GL_DRAW_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    const int width = this->Size.width();
    const int height = this->Size.height();
    gl->glBlitFramebuffer(
      0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER_, static_cast<GLuint>(readBinding));
    gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER_, static_cast<GLuint>(drawBinding));
    if (scissor)
    {
      gl->glEnable(GL_SCISSOR_TEST);
    }
    // Qt's OpenGL backend only flushes at the end of a frame, but the next copy from the render
    // window must not start before OpenGL has read the memory.
    gl->glFinish();
    return gl->glGetError() == GL_NO_ERROR;
  }

  vtkNew<vtkWebGPUSharedTexture> Shared;
  VulkanAllocator Allocator;
  VulkanAllocator::Image VulkanImage;
  // The exported memory, kept to import it into later contexts.
  int MemoryFD = -1;
  // The semaphore and layout of the last copy, until OpenGL receives the image.
  int SemaphoreFD = -1;
  GLenum Layout = GL_NONE;

  GLInterop GL;
  QRhi* CheckedRhi = nullptr;
  bool ContextIsUsable = false;
  // Objects of the context the memory was imported into.
  QOpenGLContext* Context = nullptr;
  GLuint MemoryObject = 0;
  GLuint Texture = 0;
  GLuint Semaphore = 0;
  GLuint Framebuffers[2] = { 0, 0 };
};
}

//------------------------------------------------------------------------------
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateOpenGLSharedFrame()
{
  return std::make_unique<OpenGLSharedFrame>();
}

VTK_ABI_NAMESPACE_END
#else
VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
std::unique_ptr<QVTKWebGPUSharedFrame> QVTKWebGPUCreateOpenGLSharedFrame()
{
  // Qt was built without OpenGL.
  return nullptr;
}
VTK_ABI_NAMESPACE_END
#endif
