// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkOpenGLShaderHooksForwarder
 * @brief   A vtkOpenGLRenderPass that forwards its shader hooks to functions.
 *
 * The OpenGL mappers call the shader hooks of the vtkOpenGLRenderPass instances that are in the
 * vtkOpenGLRenderPass::RenderPasses() key of a prop. A pass of RenderingOpenGL2 that derives from
 * a RenderingCore class cannot be one: it owns this helper, attaches it to the props from
 * PreRender() to PostRender(), and gives it the functions that implement its hooks.
 */

#ifndef vtkOpenGLShaderHooksForwarder_h
#define vtkOpenGLShaderHooksForwarder_h

#include "vtkObjectFactory.h"
#include "vtkOpenGLRenderPass.h"
#include "vtkRenderingOpenGL2Module.h" // For export macro

#include <functional> // For std::function
#include <string>     // For std::string

VTK_ABI_NAMESPACE_BEGIN
class VTKRENDERINGOPENGL2_NO_EXPORT vtkOpenGLShaderHooksForwarder : public vtkOpenGLRenderPass
{
public:
  static vtkOpenGLShaderHooksForwarder* New()
  {
    VTK_STANDARD_NEW_BODY(vtkOpenGLShaderHooksForwarder);
  }
  vtkTypeMacro(vtkOpenGLShaderHooksForwarder, vtkOpenGLRenderPass);

  using ReplaceFunction =
    std::function<bool(std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)>;
  using ParametersFunction = std::function<bool(
    vtkShaderProgram*, vtkAbstractMapper*, vtkProp*, vtkOpenGLVertexArrayObject*)>;

  using StageTimeFunction = std::function<vtkMTimeType()>;

  // The owner clears them before it is destroyed, since the props may still hold this helper.
  ReplaceFunction PreReplace;
  ReplaceFunction PostReplace;
  ParametersFunction Parameters;
  StageTimeFunction StageTime;

  void Render(const vtkRenderState*) override {}

  bool PreReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    return !this->PreReplace ||
      this->PreReplace(vertexShader, geometryShader, fragmentShader, mapper, prop);
  }

  bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    return !this->PostReplace ||
      this->PostReplace(vertexShader, geometryShader, fragmentShader, mapper, prop);
  }

  bool SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper* mapper, vtkProp* prop,
    vtkOpenGLVertexArrayObject* VAO = nullptr) override
  {
    return !this->Parameters || this->Parameters(program, mapper, prop, VAO);
  }

  vtkMTimeType GetShaderStageMTime() override { return this->StageTime ? this->StageTime() : 0; }

  /**
   * Add this helper to the render passes of the props of the render state, and remove it.
   */
  void Attach(const vtkRenderState* s) { this->PreRender(s); }
  void Detach(const vtkRenderState* s) { this->PostRender(s); }

  void Clear()
  {
    this->PreReplace = nullptr;
    this->PostReplace = nullptr;
    this->Parameters = nullptr;
    this->StageTime = nullptr;
  }

protected:
  vtkOpenGLShaderHooksForwarder() = default;
  ~vtkOpenGLShaderHooksForwarder() override = default;

private:
  vtkOpenGLShaderHooksForwarder(const vtkOpenGLShaderHooksForwarder&) = delete;
  void operator=(const vtkOpenGLShaderHooksForwarder&) = delete;
};
VTK_ABI_NAMESPACE_END

#endif
// VTK-HeaderTest-Exclude: vtkOpenGLShaderHooksForwarder.h
