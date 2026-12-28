// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkOpenGLShadowMapPass.h"
#include "Private/vtkOpenGLShaderHooksForwarder.h"
#include "vtkObjectFactory.h"

#include "vtkAbstractTransform.h" // for helper classes stack and concatenation
#include "vtkCamera.h"
#include "vtkImageData.h"
#include "vtkImplicitSum.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkMath.h"
#include "vtkMatrixToLinearTransform.h"
#include "vtkNew.h"
#include "vtkOpenGLCamera.h"
#include "vtkOpenGLError.h"
#include "vtkOpenGLFramebufferObject.h"
#include "vtkOpenGLPolyDataMapper.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLShadowMapBakerPass.h"
#include "vtkOverrideAttribute.h"
#include "vtkPerspectiveTransform.h"
#include "vtkProp.h"
#include "vtkPropCollection.h"
#include "vtkProperty.h"
#include "vtkRenderState.h"
#include "vtkShaderProgram.h"
#include "vtkTextureObject.h"
#include "vtkTextureUnitManager.h"
#include "vtkTransform.h"
#include "vtk_glad.h"

// debugging
#include "vtkTimerLog.h"

#include <algorithm>
#include <cassert>
#include <sstream>

// to be able to dump intermediate passes into png files for debugging.
// only for vtkShadowMapPass developers.
// #define VTK_SHADOW_MAP_PASS_DEBUG
// #define DONT_DUPLICATE_LIGHTS

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkOpenGLShadowMapPass);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkOpenGLShadowMapPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "OpenGL", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
vtkOpenGLShadowMapPass::vtkOpenGLShadowMapPass()
  : ShaderHooks(vtkSmartPointer<vtkOpenGLShaderHooksForwarder>::New())
{
  // The baker of this backend, whatever the object factory prefers.
  vtkNew<vtkOpenGLShadowMapBakerPass> baker;
  this->SetShadowMapBakerPass(baker);
  this->ShaderHooks->PreReplace = [this](std::string& vertexShader, std::string& geometryShader,
                                    std::string& fragmentShader, vtkAbstractMapper* mapper,
                                    vtkProp* prop)
  {
    return this->PreReplaceShaderValues(vertexShader, geometryShader, fragmentShader, mapper, prop);
  };
  this->ShaderHooks->PostReplace = [this](std::string& vertexShader, std::string& geometryShader,
                                     std::string& fragmentShader, vtkAbstractMapper* mapper,
                                     vtkProp* prop)
  {
    return this->PostReplaceShaderValues(
      vertexShader, geometryShader, fragmentShader, mapper, prop);
  };
  this->ShaderHooks->Parameters = [this](vtkShaderProgram* program, vtkAbstractMapper* mapper,
                                    vtkProp* prop, vtkOpenGLVertexArrayObject* vao)
  { return this->SetShaderParameters(program, mapper, prop, vao); };
  // A subclass may override GetShaderStageMTime(): the changes of the receivers still rebuild the
  // shaders.
  this->ShaderHooks->StageTime = [this]()
  { return std::max(this->GetShaderStageMTime(), this->ReceiversChanged.GetMTime()); };
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapPass::UpdateReceivers(vtkRenderer* renderer)
{
  std::unordered_map<vtkProp*, bool> receivers;
  bool changed = false;
  vtkPropCollection* props = renderer->GetViewProps();
  vtkCollectionSimpleIterator it;
  vtkProp* prop;
  for (props->InitTraversal(it); (prop = props->GetNextProp(it));)
  {
    vtkInformation* keys = prop->GetPropertyKeys();
    const bool receiver = !keys || !keys->Has(vtkShadowMapPass::RECEIVER()) ||
      keys->Get(vtkShadowMapPass::RECEIVER()) != 0;
    receivers[prop] = receiver;
    auto last = this->Receivers.find(prop);
    changed = changed || (last != this->Receivers.end() && last->second != receiver);
  }
  this->Receivers.swap(receivers);
  if (changed)
  {
    this->ReceiversChanged.Modified();
  }
}

//------------------------------------------------------------------------------
vtkMTimeType vtkOpenGLShadowMapPass::GetShaderStageMTime()
{
  return 0;
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapPass::SetActiveDrawBuffers(unsigned int count)
{
  // As vtkSetMacro did when this class was a vtkOpenGLRenderPass.
  if (this->ShaderHooks->GetActiveDrawBuffers() != count)
  {
    this->ShaderHooks->SetActiveDrawBuffers(count);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
unsigned int vtkOpenGLShadowMapPass::GetActiveDrawBuffers()
{
  return this->ShaderHooks->GetActiveDrawBuffers();
}

//------------------------------------------------------------------------------
vtkOpenGLShadowMapPass::~vtkOpenGLShadowMapPass()
{
  // The props may still hold the helper.
  this->ShaderHooks->Clear();
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
// Description:
// Perform rendering according to a render state \p s.
// \pre s_exists: s!=0
void vtkOpenGLShadowMapPass::Render(const vtkRenderState* s)
{
  assert("pre: s_exists" && s != nullptr);

  this->NumberOfRenderedProps = 0;

  // Before any OpenGL call: without a vtkOpenGLRenderer, there may be no OpenGL context.
  vtkOpenGLRenderer* r = vtkOpenGLRenderer::SafeDownCast(s->GetRenderer());
  auto* baker = vtkOpenGLShadowMapBakerPass::SafeDownCast(this->ShadowMapBakerPass);
  if ((r == nullptr || (this->ShadowMapBakerPass != nullptr && baker == nullptr)) &&
    !this->WarnedAboutRenderer)
  {
    vtkWarningMacro(<< "No shadows are drawn: vtkOpenGLShadowMapPass needs a vtkOpenGLRenderer "
                       "and a vtkOpenGLShadowMapBakerPass. Create the passes with "
                       "vtkShadowMapPass::New() to get those of the rendering backend in use.");
    this->WarnedAboutRenderer = true;
  }
  if (r == nullptr)
  {
    if (this->DelegatePass != nullptr)
    {
      this->DelegatePass->Render(s);
      this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();
    }
    return;
  }
  vtkOpenGLClearErrorMacro();
  vtkOpenGLCamera* cam = static_cast<vtkOpenGLCamera*>(r->GetActiveCamera());

  if (this->ShadowMapBakerPass != nullptr && this->DelegatePass != nullptr)
  {
    this->ShadowTextureUnits.clear();
    this->ShadowAttenuation.clear();
    this->ShadowParallel.clear();

    if (baker == nullptr || !baker->GetHasShadows())
    {
      this->DelegatePass->Render(s);
      this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();
      return;
    }

    vtkLightCollection* lights = r->GetLights();
    this->ShadowTextureUnits.resize(lights->GetNumberOfItems());
    this->ShadowAttenuation.resize(lights->GetNumberOfItems());
    this->ShadowParallel.resize(lights->GetNumberOfItems());

    // get the shadow maps and activate them
    int shadowingLightIndex = 0;
    int lightIndex = 0;
    vtkLight* light = nullptr;
    for (lights->InitTraversal(), light = lights->GetNextItem(); light != nullptr;
         light = lights->GetNextItem(), lightIndex++)
    {
      this->ShadowTextureUnits[lightIndex] = -1;
      if (vtkShadowMapBakerPass::LightCreatesShadow(light))
      {
        vtkTextureObject* map = baker->GetShadowMaps()[static_cast<size_t>(shadowingLightIndex)];
        // activate the texture map
        map->Activate();
        this->ShadowTextureUnits[lightIndex] = map->GetTextureUnit();
        this->ShadowAttenuation[lightIndex] = light->GetShadowAttenuation();
        this->ShadowParallel[lightIndex] = light->GetPositional() ? 0 : 1;
        shadowingLightIndex++;
      }
    }

    vtkNew<vtkMatrix4x4> tmp;
    vtkNew<vtkMatrix4x4> mat;
    vtkNew<vtkPerspectiveTransform> transform;

    vtkMatrix4x4* wcdc;
    vtkMatrix4x4* wcvc;
    vtkMatrix3x3* norms;
    vtkMatrix4x4* vcdc;
    cam->GetKeyMatrices(r, wcvc, norms, vcdc, wcdc);

    mat->DeepCopy(wcvc);
    mat->Transpose();
    mat->Invert();

    vtkNew<vtkMatrixToLinearTransform> viewCamera_Inv;
    viewCamera_Inv->SetInput(mat);

    // identity. pre-multiply mode
    transform->Translate(0.5, 0.5, 0.5); // bias
    transform->Scale(0.5, 0.5, 0.5);     // scale

    this->ShadowTransforms.clear();
    shadowingLightIndex = 0;
    for (lights->InitTraversal(), light = lights->GetNextItem(), lightIndex = 0; light != nullptr;
         light = lights->GetNextItem(), lightIndex++)
    {
      if (this->ShadowTextureUnits[lightIndex] >= 0)
      {
        vtkCamera* lightCamera = baker->GetLightCameras()[static_cast<size_t>(shadowingLightIndex)];
        transform->Push();
        transform->Concatenate(lightCamera->GetProjectionTransformObject(1, -1, 1));
        transform->Concatenate(lightCamera->GetViewTransformObject());
        transform->Concatenate(viewCamera_Inv);
        transform->GetMatrix(tmp);
        transform->Pop();
        tmp->Transpose();
        for (int i = 0; i < 4; i++)
        {
          for (int j = 0; j < 4; j++)
          {
            this->ShadowTransforms.push_back(tmp->Element[i][j]);
          }
        }
        ++shadowingLightIndex;
      }
    }

    // build the shader code
    this->BuildShaderCode();
    this->UpdateReceivers(r);

    // Setup property keys for actors:
    this->ShaderHooks->Attach(s);

    // render with shadows
    // note this time we use the list of props after culling.
    this->DelegatePass->Render(s);
    this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();

    // now deactivate the shadow maps
    shadowingLightIndex = 0;
    for (lights->InitTraversal(), light = lights->GetNextItem(), lightIndex = 0; light != nullptr;
         light = lights->GetNextItem(), lightIndex++)
    {
      if (vtkShadowMapBakerPass::LightCreatesShadow(light))
      {
        vtkTextureObject* map = baker->GetShadowMaps()[static_cast<size_t>(shadowingLightIndex)];
        // activate the texture map
        map->Deactivate();
        shadowingLightIndex++;
      }
    }

    this->ShaderHooks->Detach(s);
  }
  else
  {
    vtkWarningMacro(<< " no ShadowMapBakerPass or no OpaqueSequence on the ShadowMapBakerPass.");
  }

  vtkOpenGLCheckErrorMacro("failed after Render");
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapPass::SetShaderParameters(vtkShaderProgram* program,
  vtkAbstractMapper* mapper, vtkProp* prop, vtkOpenGLVertexArrayObject* vtkNotUsed(VAO))
{
  auto* baker = vtkOpenGLShadowMapBakerPass::SafeDownCast(this->ShadowMapBakerPass);
  if (baker == nullptr || !vtkOpenGLShadowMapPass::IsReceiver(mapper, prop))
  {
    return true;
  }

  size_t numLights = this->ShadowTextureUnits.size();

  // how many lights have shadow maps
  int numSMT = 0;
  float transform[16];
  std::ostringstream toString;

  // We have to use the same exponential constant that was used when baking.
  program->SetUniformf("depthC", baker->GetExponentialConstant());
  for (size_t i = 0; i < numLights; i++)
  {
    if (this->ShadowTextureUnits[i] >= 0)
    {
      for (int j = 0; j < 16; j++)
      {
        transform[j] = this->ShadowTransforms[numSMT * 16 + j];
      }
      toString.str("");
      toString.clear();
      toString << numSMT;
      program->SetUniformf(
        std::string("shadowAttenuation" + toString.str()).c_str(), this->ShadowAttenuation[i]);
      program->SetUniformi(
        std::string("shadowMap" + toString.str()).c_str(), this->ShadowTextureUnits[i]);
      program->SetUniformMatrix4x4(
        std::string("shadowTransform" + toString.str()).c_str(), transform);

      program->SetUniformi(
        std::string("shadowParallel" + toString.str()).c_str(), this->ShadowParallel[i]);

      vtkCamera* lightCamera = baker->GetLightCameras()[static_cast<size_t>(numSMT)];
      double* crange = lightCamera->GetClippingRange();
      program->SetUniformf(std::string("shadowNearZ" + toString.str()).c_str(), crange[0]);
      program->SetUniformf(std::string("shadowFarZ" + toString.str()).c_str(), crange[1]);

      numSMT++;
    }
  }

  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapPass::PreReplaceShaderValues(
  std::string&, std::string&, std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop)
{
  if (!vtkOpenGLShadowMapPass::IsReceiver(mapper, prop))
  {
    return true;
  }

  // build the values
  this->BuildShaderCode();

  vtkShaderProgram::Substitute(
    fragmentShader, "//VTK::Light::Dec", this->GetFragmentDeclaration(), false);
  vtkShaderProgram::Substitute(
    fragmentShader, "//VTK::Light::Impl", this->GetFragmentImplementation(), false);

  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapPass::PostReplaceShaderValues(
  std::string&, std::string&, std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop)
{
  if (!vtkOpenGLShadowMapPass::IsReceiver(mapper, prop))
  {
    return true;
  }

  size_t numLights = this->ShadowTextureUnits.size();

  for (size_t i = 0; i < numLights; ++i)
  {
    vtkActor* actor = vtkActor::SafeDownCast(prop);

    if (actor)
    {
      vtkProperty* property = actor->GetProperty();

      if (property && property->GetInterpolation() != VTK_PBR)
      {
        std::ostringstream toString1;
        std::ostringstream toString2;
        toString1 << "diffuse += (df * lightColor" << i << ");";
        toString2 << "diffuse += (df * factor" << i << ".r * lightColor" << i << ");";
        // example of using thickness for subsurface scattering below
        // toString2 << "diffuse += (max(0.2, dot(normalVCVSOutput, lightDirectionVC" << i << ")) *
        // ambientColorUniform * pow(0.5, 30.0*factor" << i << ".g - 0.1) + df * factor" << i << ".r
        // * lightColor" << i << ");";
        vtkShaderProgram::Substitute(fragmentShader, toString1.str(), toString2.str(), false);
        std::ostringstream toString3;
        std::ostringstream toString4;
        toString3 << "specular += (sf * lightColor" << i << ");";
        toString4 << "specular += (sf * factor" << i << ".r * lightColor" << i << ");";
        vtkShaderProgram::Substitute(fragmentShader, toString3.str(), toString4.str(), false);
      }
      else
      {
        // for PBR
        std::ostringstream toString1;
        std::ostringstream toString2;
        toString1 << "radiance = lightColor" << i << ";";
        toString2 << "radiance = factor" << i << ".r * lightColor" << i << ";";
        vtkShaderProgram::Substitute(fragmentShader, toString1.str(), toString2.str(), false);
      }
    }
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapPass::BuildShaderCode()
{
  size_t numLights = this->ShadowTextureUnits.size();

  // count how many lights have shadow maps
  int numSMT = 0;
  for (size_t i = 0; i < numLights; i++)
  {
    if (this->ShadowTextureUnits[i] >= 0)
    {
      numSMT++;
    }
  }

  std::ostringstream toString;
  toString.str("");
  toString.clear();
  toString << this->ShadowMapBakerPass->GetResolution();

  std::string fdec =
    "//VTK::Light::Dec\n"
    "uniform float depthC;\n"
    //"float calcShadow(in vec4 vert,\n"
    "vec2 calcShadow(in vec4 vert,\n"
    "                  in sampler2D shadowMap,\n"
    "                  in mat4 shadowTransform,\n"
    "                  in float attenuation,\n"
    "                  in int shadowParallel,\n"
    "                  in float sNearZ, in float sFarZ)\n"
    "{\n"
    "  vec4 shadowCoord = shadowTransform*vert;\n"
    "  float expFactor = 1.0;\n"
    "  float thickness = 0.0;\n"
    "  if(shadowCoord.w > 0.0)\n"
    "  {\n"
    "    vec2 projected = shadowCoord.xy/shadowCoord.w;\n"
    "    if(projected.x >= 0.0 && projected.x <= 1.0\n"
    "       && projected.y >= 0.0 && projected.y <= 1.0)\n"
    "    {\n"
    "      float ldepth = shadowCoord.z;\n"
    "      if (shadowParallel == 0) { ldepth =  (shadowCoord.w - sNearZ)/(sFarZ - sNearZ); }\n"
    "      float depthCExpActual = exp(- depthC*ldepth);\n"
    "      float depthCExpBlured = texture2D(shadowMap,projected).r;\n"
    "      if (depthCExpBlured <= 1.0)\n"
    "      {\n"
    "        // Baked values are exp(c*d) with d >= 0, so <= 1 means no occluder was written.\n"
    "        expFactor = 1.0;\n"
    "      }\n"
    "      else\n"
    "      {\n"
    "        expFactor = depthCExpBlured * depthCExpActual;\n"
    "        float depth = log(depthCExpBlured)/depthC;\n"
    "        thickness = clamp(ldepth - depth, 0.0, 1.0)*(sFarZ - sNearZ);\n"
    "        if (expFactor > 1.0) { expFactor = 1.0; }\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  return vec2(1.0 - attenuation + attenuation*expFactor, thickness);\n"
    "}\n";

  for (int i = 0; i < numSMT; i++)
  {
    toString.str("");
    toString.clear();
    toString << i;
    fdec += "uniform int shadowParallel" + toString.str() +
      ";\n"
      "uniform float shadowNearZ" +
      toString.str() +
      ";\n"
      "uniform float shadowFarZ" +
      toString.str() +
      ";\n"
      "uniform float shadowAttenuation" +
      toString.str() +
      ";\n"
      "uniform sampler2D shadowMap" +
      toString.str() +
      ";\n"
      "uniform mat4 shadowTransform" +
      toString.str() + ";\n";
  }

  // build the code for the lighting factors
  toString.str("");
  toString.clear();
  numSMT = 0;
  for (size_t i = 0; i < numLights; i++)
  {
    //    toString << "float factor" << i << " = ";
    toString << "  vec2 factor" << i << " = ";
    if (i < numLights && this->ShadowTextureUnits[i] >= 0)
    {
      std::ostringstream toString2;
      toString2 << numSMT;
      toString << "calcShadow(vertexVC, shadowMap" << toString2.str() << ", shadowTransform"
               << toString2.str() << ", shadowAttenuation" << toString2.str() << ", shadowParallel"
               << toString2.str() << ", shadowNearZ" << toString2.str() << ", shadowFarZ"
               << toString2.str() << ");\n";
      numSMT++;
    }
    else
    {
      toString << "vec2(1.0);\n";
    }
  }

  // compute the factors then do the normal lighting
  toString << "//VTK::Light::Impl\n";
  this->FragmentDeclaration = fdec;
  this->FragmentImplementation = toString.str();
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapPass::IsReceiver(vtkAbstractMapper* mapper, vtkProp* prop)
{
  if (!prop->GetVisibility())
  {
    return false;
  }

  // only lit actors can be shadow receivers
  vtkActor* actor = vtkActor::SafeDownCast(prop);
  if (!actor || actor->GetProperty()->GetLighting() == 0)
  {
    return false;
  }

  // If drawing points, lines, or spheres, they should not receive shadows
  // Note that spheres are supposed to receive shadows but the fragment shader "vertexVC" variable
  // is the same for all fragments resulting in incorrect shadow calculation
  vtkOpenGLPolyDataMapper* glmapper = vtkOpenGLPolyDataMapper::SafeDownCast(mapper);
  if (glmapper &&
    ((glmapper->DrawingLines(actor) && !glmapper->DrawingTubes(actor)) ||
      glmapper->DrawingPoints(actor)))
  {
    return false;
  }

  vtkInformation* keys = prop->GetPropertyKeys();
  if (keys && keys->Has(vtkShadowMapPass::RECEIVER()))
  {
    return keys->Get(vtkShadowMapPass::RECEIVER()) != 0;
  }
  return true;
}

VTK_ABI_NAMESPACE_END
