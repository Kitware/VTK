// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// #include "vtkAbstractTransform.h" // for helper classes stack and concatenation
#include "vtkOpenGLShadowMapBakerPass.h"
#include "Private/vtkOpenGLShaderHooksForwarder.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkLightsPass.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkOpenGLCamera.h"
#include "vtkOpenGLCameraPass.h"
#include "vtkOpenGLError.h"
#include "vtkOpenGLFramebufferObject.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLState.h"
#include "vtkOverrideAttribute.h"
#include "vtkProp.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderState.h"
#include "vtkSequencePass.h"
#include "vtkShaderProgram.h"
#include "vtkTextureObject.h"

#include <cassert>
#include <sstream>

// debugging
#include "vtkTimerLog.h"

#include <iostream>

// to be able to dump intermediate passes into png files for debugging.
// only for vtkShadowMapBakerPass developers.
// #define VTK_SHADOW_MAP_BAKER_PASS_DEBUG
// #define DONT_DUPLICATE_LIGHTS

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkOpenGLShadowMapBakerPass);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkOpenGLShadowMapBakerPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "OpenGL", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
// helper function to compute the mNearest point in a given direction.
// To be called several times, with initialized = false the first time.
void vtkOpenGLShadowMapBakerPass::PointNearFar(
  double* v, double* pt, double* dir, double& mNear, double& mFar, bool initialized)
{
  double diff[3];
  diff[0] = v[0] - pt[0];
  diff[1] = v[1] - pt[1];
  diff[2] = v[2] - pt[2];
  double dot = vtkMath::Dot(diff, dir);
  if (initialized)
  {
    mNear = std::min(dot, mNear);
    mFar = std::max(dot, mFar);
  }
  else
  {
    mNear = dot;
    mFar = dot;
  }
}

//------------------------------------------------------------------------------
// compute the min/max of the projection of a box in a given direction.
void vtkOpenGLShadowMapBakerPass::BoxNearFar(
  double* bb, double* pt, double* dir, double& mNear, double& mFar)
{
  double v[3];
  v[0] = bb[0];
  v[1] = bb[2];
  v[2] = bb[4];
  PointNearFar(v, pt, dir, mNear, mFar, false);

  v[0] = bb[1];
  v[1] = bb[2];
  v[2] = bb[4];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[0];
  v[1] = bb[3];
  v[2] = bb[4];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[1];
  v[1] = bb[3];
  v[2] = bb[4];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[0];
  v[1] = bb[2];
  v[2] = bb[5];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[1];
  v[1] = bb[2];
  v[2] = bb[5];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[0];
  v[1] = bb[3];
  v[2] = bb[5];
  PointNearFar(v, pt, dir, mNear, mFar, true);

  v[0] = bb[1];
  v[1] = bb[3];
  v[2] = bb[5];
  PointNearFar(v, pt, dir, mNear, mFar, true);
}

//------------------------------------------------------------------------------
vtkOpenGLShadowMapBakerPass::vtkOpenGLShadowMapBakerPass()
  : ShaderHooks(vtkSmartPointer<vtkOpenGLShaderHooksForwarder>::New())
{
  this->FrameBufferObject = nullptr;
  this->NeedUpdate = true;
  this->CurrentLightIndex = 0;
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
  this->ShaderHooks->StageTime = [this]() { return this->GetShaderStageMTime(); };

  // The delegate of an OpenGL pass, whatever the object factory prefers.
  vtkNew<vtkOpenGLCameraPass> camP;
  vtkNew<vtkSequencePass> seqP;
  vtkNew<vtkLightsPass> lightP;
  vtkNew<vtkOpaquePass> opaqueP;
  camP->SetDelegatePass(seqP);
  vtkNew<vtkRenderPassCollection> rpc;
  rpc->AddItem(lightP);
  rpc->AddItem(opaqueP);
  seqP->SetPasses(rpc);
  this->SetDelegatePass(camP);
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapBakerPass::PostReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkOpenGLShadowMapBakerPass::GetShaderStageMTime()
{
  return 0;
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapBakerPass::SetActiveDrawBuffers(unsigned int count)
{
  // As vtkSetMacro did when this class was a vtkOpenGLRenderPass.
  if (this->ShaderHooks->GetActiveDrawBuffers() != count)
  {
    this->ShaderHooks->SetActiveDrawBuffers(count);
    this->Modified();
  }
}

//------------------------------------------------------------------------------
unsigned int vtkOpenGLShadowMapBakerPass::GetActiveDrawBuffers()
{
  return this->ShaderHooks->GetActiveDrawBuffers();
}

//------------------------------------------------------------------------------
vtkOpenGLShadowMapBakerPass::~vtkOpenGLShadowMapBakerPass()
{
  // The props may still hold the helper.
  this->ShaderHooks->Clear();
  if (this->FrameBufferObject != nullptr)
  {
    vtkErrorMacro(<< "FrameBufferObject should have been deleted in ReleaseGraphicsResources().");
  }

  if (!this->ShadowMaps.empty())
  {
    vtkErrorMacro(<< "ShadowMaps should have been deleted in ReleaseGraphicsResources().");
  }
  if (!this->LightCameras.empty())
  {
    vtkErrorMacro(<< "LightCameras should have been deleted in ReleaseGraphicsResources().");
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapBakerPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "ShadowMaps: " << this->ShadowMaps.size() << endl;
}

//------------------------------------------------------------------------------
std::vector<vtkSmartPointer<vtkTextureObject>>& vtkOpenGLShadowMapBakerPass::GetShadowMaps()
{
  return this->ShadowMaps;
}

//------------------------------------------------------------------------------
std::vector<vtkSmartPointer<vtkCamera>>& vtkOpenGLShadowMapBakerPass::GetLightCameras()
{
  return this->LightCameras;
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapBakerPass::GetNeedUpdate()
{
  return this->NeedUpdate;
}

//------------------------------------------------------------------------------
void vtkOpenGLShadowMapBakerPass::SetUpToDate()
{
  this->NeedUpdate = false;
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapBakerPass::IsOccluder(vtkProp* prop)
{
  if (!prop->GetVisibility())
  {
    return false;
  }
  vtkInformation* keys = prop->GetPropertyKeys();
  if (keys && keys->Has(vtkShadowMapBakerPass::OCCLUDER()))
  {
    return keys->Get(vtkShadowMapBakerPass::OCCLUDER()) != 0;
  }
  return prop->HasOpaqueGeometry();
}

//------------------------------------------------------------------------------
// Description:
// Perform rendering according to a render state \p s.
// \pre s_exists: s!=0
void vtkOpenGLShadowMapBakerPass::Render(const vtkRenderState* s)
{
  assert("pre: s_exists" && s != nullptr);

  this->NumberOfRenderedProps = 0;
  this->HasShadows = false;

  // Before any OpenGL call: without a vtkOpenGLRenderer, there may be no OpenGL context.
  vtkOpenGLRenderer* r = vtkOpenGLRenderer::SafeDownCast(s->GetRenderer());
  if (r == nullptr)
  {
    if (!this->WarnedAboutRenderer)
    {
      vtkWarningMacro(<< "Nothing is baked: vtkOpenGLShadowMapBakerPass needs a vtkOpenGLRenderer. "
                         "Create the pass with vtkShadowMapBakerPass::New() to get the one of the "
                         "rendering backend in use.");
      this->WarnedAboutRenderer = true;
    }
    return;
  }
  vtkOpenGLClearErrorMacro();
  vtkOpenGLRenderWindow* context = static_cast<vtkOpenGLRenderWindow*>(r->GetRenderWindow());
  vtkOpenGLState* ostate = context->GetState();

  if (this->DelegatePass != nullptr)
  {
    // Disable the scissor test during the shadow map pass.
    vtkOpenGLState::ScopedglEnableDisable ssaver(ostate, GL_SCISSOR_TEST);
    ostate->vtkglDisable(GL_SCISSOR_TEST);

    // Shadow mapping requires:
    // 1. at least one spotlight, not front light
    // 2. at least one receiver, in the list of visible props after culling
    // 3. at least one occluder, in the list of visible props before culling

    vtkLightCollection* lights = r->GetLights();
    lights->InitTraversal();
    vtkLight* l = lights->GetNextItem();
    bool hasLight = false;
    while (!hasLight && l != nullptr)
    {
      hasLight = vtkShadowMapBakerPass::LightCreatesShadow(l);
      l = lights->GetNextItem();
    }

    std::vector<vtkProp*> propArray;
    vtkMTimeType latestPropTime = 0;

    if (hasLight)
    {
      // at least one receiver?
      vtkCollectionSimpleIterator pit;
      vtkPropCollection* props = r->GetViewProps();
      props->InitTraversal(pit);
      vtkProp* p = props->GetNextProp(pit);
      propArray.reserve(props->GetNumberOfItems());
      while (p != nullptr)
      {
        vtkMTimeType mTime = p->GetMTime();
        latestPropTime = std::max(latestPropTime, mTime);
        if (vtkOpenGLShadowMapBakerPass::IsOccluder(p))
        {
          propArray.push_back(p);
        }
        p = props->GetNextProp(pit);
      }
    }
    this->HasShadows = !propArray.empty();
    if (propArray.empty())
    {
      // Nothing to bake.
      return;
    }

    // Shadow mapping starts here.
    // 1. Create a shadow map for each spotlight.

    // Do we need to recreate shadow maps?
    this->NeedUpdate = this->LastRenderTime < lights->GetMTime();
    if (!this->NeedUpdate)
    {
      lights->InitTraversal();
      l = lights->GetNextItem();
      while (!this->NeedUpdate && l != nullptr)
      {
        this->NeedUpdate = this->LastRenderTime < l->GetMTime();
        l = lights->GetNextItem();
      }
    }
    if (!this->NeedUpdate)
    {
      this->NeedUpdate = this->LastRenderTime < r->GetViewProps()->GetMTime() ||
        this->LastRenderTime < latestPropTime;
    }

    if (!this->NeedUpdate)
    {
      size_t i = 0;
      while (i < propArray.size())
      {
        this->NeedUpdate = this->LastRenderTime < propArray[i]->GetMTime();
        ++i;
      }
    }

    bool autoLight = r->GetAutomaticLightCreation() == 1;
    vtkCamera* realCamera = r->GetActiveCamera();
    vtkRenderState s2(r);
    if (this->NeedUpdate) // create or re-create the shadow maps.
    {
#ifdef VTK_SHADOW_MAP_BAKER_PASS_DEBUG
      std::cout << "update the shadow maps" << endl;
#endif

      realCamera->Register(this);

      // 1. Create a new render state with an FBO.

      // We need all the visible props, including the one culled out by the
      // camera,  because they can cast shadows too (ie being visible from the
      // light cameras)
      s2.SetPropArrayAndCount(propArray.data(), static_cast<int>(propArray.size()));

      if (this->FrameBufferObject == nullptr)
      {
        this->FrameBufferObject = vtkSmartPointer<vtkOpenGLFramebufferObject>::New();
        this->FrameBufferObject->SetContext(context);
        context->GetState()->PushFramebufferBindings();
        this->FrameBufferObject->Resize(this->Resolution, this->Resolution);
        this->FrameBufferObject->Bind();
        this->FrameBufferObject->AddDepthAttachment();
      }
      else
      {
        context->GetState()->PushFramebufferBindings();
      }
      this->FrameBufferObject->Bind();
      s2.SetFrameBuffer(this->FrameBufferObject);

      lights->InitTraversal();
      l = lights->GetNextItem();
      size_t numberOfShadowLights = 0;
      while (l != nullptr)
      {
        if (vtkShadowMapBakerPass::LightCreatesShadow(l))
        {
          ++numberOfShadowLights;
        }
        l = lights->GetNextItem();
      }

      this->ShadowMaps.resize(numberOfShadowLights);
      this->LightCameras.resize(numberOfShadowLights);

      r->SetAutomaticLightCreation(false);

      r->UpdateLightsGeometryToFollowCamera();
      double bb[6];
      vtkMath::UninitializeBounds(bb);
      vtkPropCollection* props = r->GetViewProps();
      vtkCollectionSimpleIterator cookie;
      props->InitTraversal(cookie);
      vtkProp* prop;
      bool first = true;
      while ((prop = props->GetNextProp(cookie)) != nullptr)
      {
        if (!vtkOpenGLShadowMapBakerPass::IsOccluder(prop))
        {
          continue;
        }
        const double* bounds = prop->GetBounds();
        if (!bounds)
        {
          continue;
        }
        if (first)
        {
          bb[0] = bounds[0];
          bb[1] = bounds[1];
          bb[2] = bounds[2];
          bb[3] = bounds[3];
          bb[4] = bounds[4];
          bb[5] = bounds[5];
        }
        else
        {
          bb[0] = (bb[0] < bounds[0] ? bb[0] : bounds[0]);
          bb[1] = (bb[1] > bounds[1] ? bb[1] : bounds[1]);
          bb[2] = (bb[2] < bounds[2] ? bb[2] : bounds[2]);
          bb[3] = (bb[3] > bounds[3] ? bb[3] : bounds[3]);
          bb[4] = (bb[4] < bounds[4] ? bb[4] : bounds[4]);
          bb[5] = (bb[5] > bounds[5] ? bb[5] : bounds[5]);
        }
        first = false;
      }

      // Rendering a map for each light requires creating a camera from that
      // light's perspective and doing an opaque rendering pass. That opaque
      // rendering pass, in turn, updates the light transforms relative to that
      // particular light camera. When it comes time to create a camera for
      // a subsequent light, we need to restore it to its original light
      // transform. We cache them here so we can restore them later.
      std::map<vtkLight*, vtkSmartPointer<vtkMatrix4x4>> cachedLightTransforms;
      lights->InitTraversal();
      l = lights->GetNextItem();
      while (l != nullptr)
      {
        if (!l->GetSwitch() || !vtkShadowMapBakerPass::LightCreatesShadow(l) ||
          l->GetTransformMatrix() == nullptr)
        {
          cachedLightTransforms[l] = nullptr;
        }
        else
        {
          cachedLightTransforms[l] = vtkNew<vtkMatrix4x4>();
          cachedLightTransforms[l]->DeepCopy(l->GetTransformMatrix());
        }
        l = lights->GetNextItem();
      }

      lights->InitTraversal();
      l = lights->GetNextItem();
      this->CurrentLightIndex = 0;

      // Setup property keys for actors:
      this->ShaderHooks->Register(s);

      while (l != nullptr)
      {
        if (vtkShadowMapBakerPass::LightCreatesShadow(l))
        {
          // Restore the light's original matrix.
          vtkMatrix4x4* cachedTransform = cachedLightTransforms.at(l);
          if (cachedTransform != nullptr)
          {
            // Restore values without tweaking modified time.
            vtkMatrix4x4::DeepCopy(*l->GetTransformMatrix()->Element, *cachedTransform->Element);
          }
          else
          {
            // This may be redundant; it is unlikely if the light didn't
            // originally have a transform that it would pick one up.
            l->SetTransformMatrix(nullptr);
          }
          vtkSmartPointer<vtkTextureObject>& map = this->ShadowMaps[this->CurrentLightIndex];
          if (map == nullptr)
          {
            map = vtkSmartPointer<vtkTextureObject>::New();
            map->SetMagnificationFilter(vtkTextureObject::Linear);
            map->SetMinificationFilter(vtkTextureObject::Linear);
            map->SetWrapS(vtkTextureObject::ClampToEdge);
            map->SetWrapT(vtkTextureObject::ClampToEdge);
            map->SetWrapR(vtkTextureObject::ClampToEdge);
            map->SetContext(context);
            map->Allocate2D(this->Resolution, this->Resolution, 1, VTK_FLOAT);
          }
          vtkSmartPointer<vtkCamera>& lightCamera = this->LightCameras[this->CurrentLightIndex];
          if (lightCamera == nullptr)
          {
            // The OpenGL renderer draws through an OpenGL camera, whatever the factory prefers.
            lightCamera = vtkSmartPointer<vtkOpenGLCamera>::New();
            // The map is square and vtkShadowMapPass samples it assuming aspect 1:1
            lightCamera->SetExplicitAspectRatio(1.0);
            lightCamera->UseExplicitAspectRatioOn();
          }

          // Build light camera
          this->BuildCameraLight(l, bb, lightCamera);
          r->SetActiveCamera(lightCamera);

          // map->Activate();
          this->FrameBufferObject->AddColorAttachment(0, map);
          this->FrameBufferObject->ActivateBuffer(0);
          this->FrameBufferObject->Resize(
            static_cast<int>(this->Resolution), static_cast<int>(this->Resolution));
          this->FrameBufferObject->StartNonOrtho(
            static_cast<int>(this->Resolution), static_cast<int>(this->Resolution));

          //          glColorMask(GL_TRUE,GL_FALSE,GL_FALSE,GL_FALSE);
          ostate->vtkglDepthMask(GL_TRUE);
          // glClear(GL_DEPTH_BUFFER_BIT);

          ostate->vtkglEnable(GL_DEPTH_TEST);
          this->DelegatePass->Render(&s2);

          this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();

          if (this->CompositeZPass != nullptr)
          {
            this->CompositeZPass->Render(&s2);
          }

          r->SetActiveCamera(realCamera); // reset the camera

#ifdef VTK_SHADOW_MAP_BAKER_PASS_DEBUG
          std::cout << "finish1 lightIndex=" << lightIndex << endl;
          glFinish();
#endif

          map->Deactivate();
          ++this->CurrentLightIndex;
        }
        l = lights->GetNextItem();
      }
      this->ShaderHooks->Unregister(s);
      this->LastRenderTime.Modified(); // was a BUG

      // back to the original frame buffer.
      context->GetState()->PopFramebufferBindings();

      // Restore real camera.
      r->SetActiveCamera(realCamera);
      realCamera->UnRegister(this);

      ostate->vtkglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      ostate->vtkglEnable(GL_DEPTH_TEST);
      ostate->vtkglDepthFunc(GL_LEQUAL);

      r->SetAutomaticLightCreation(autoLight);

    } // end of the shadow map creations.
  }
  else
  {
    vtkWarningMacro(<< " no delegate.");
  }

  vtkOpenGLCheckErrorMacro("failed after Render");
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapBakerPass::SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper*,
  vtkProp*, vtkOpenGLVertexArrayObject* vtkNotUsed(VAO))
{
  vtkCamera* lightCamera = this->LightCameras[this->CurrentLightIndex];
  double* crange = lightCamera->GetClippingRange();

  program->SetUniformf("depthC", this->ExponentialConstant);
  program->SetUniformf("nearZ", crange[0]);
  program->SetUniformf("farZ", crange[1]);

  // clipz = (2.0*frag.z - 1)/frag.w
  // Eyez = 2fn/(- f - n) + (f - n)*clipz/( - f - n);
  // Store 0 to 1.0 as near to far

  // for perspective..
  // use (1.0/fragCoord.w - near)/(far - near)
  // which is distance from the lights near plane
  // scaled from 0.0 to 1.0 where 1.0 is the far plane

  // for parallel it is linear in Z

  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLShadowMapBakerPass::PreReplaceShaderValues(
  std::string&, std::string&, std::string& fragmentShader, vtkAbstractMapper*, vtkProp*)
{
  vtkShaderProgram::Substitute(fragmentShader, "//VTK::Light::Dec",
    "//VTK::Light::Dec\n"
    "uniform float nearZ;\n"
    "uniform float farZ;\n"
    "uniform float depthC;\n",
    false);
  vtkShaderProgram::Substitute(fragmentShader, "//VTK::Light::Impl",
    "//VTK::Light::Impl\n"
    "float ldepth =  gl_FragCoord.z;\n" // parallel proj
    "if (cameraParallel == 0) { ldepth =  (1.0/gl_FragCoord.w - nearZ)/(farZ - nearZ); }\n"
    //"gl_FragData[0].r = ldepth;\n",
    "gl_FragData[0].r = exp(depthC * ldepth);\n",
    //"gl_FragDepth = gl_FragDepth;\n",
    false);

  return true;
}

//------------------------------------------------------------------------------
// Description:
// Build a camera from spot light parameters.
// \pre light_exists: light!=0
// \pre light_is_spotlight: light->LightTypeIsSceneLight() && light->GetPositional() &&
// light->GetConeAngle() < 90.0 \pre camera_exists: camera!=0
void vtkOpenGLShadowMapBakerPass::BuildCameraLight(
  vtkLight* light, double* boundingBox, vtkCamera* lcamera)
{
  assert("pre: light_exists" && light != nullptr);
  assert("pre: camera_exists" && lcamera != nullptr);

  lcamera->SetPosition(light->GetTransformedPosition());
  lcamera->SetFocalPoint(light->GetTransformedFocalPoint());

  double dir[3];
  dir[0] = lcamera->GetFocalPoint()[0] - lcamera->GetPosition()[0];
  dir[1] = lcamera->GetFocalPoint()[1] - lcamera->GetPosition()[1];
  dir[2] = lcamera->GetFocalPoint()[2] - lcamera->GetPosition()[2];
  vtkMath::Normalize(dir);
  double vx[3], vup[3];
  vtkMath::Perpendiculars(dir, vx, vup, 0);
  double mNear, mFar;
  this->BoxNearFar(boundingBox, lcamera->GetPosition(), dir, mNear, mFar);
  lcamera->SetViewUp(vup);

  if (light->GetPositional())
  {
    assert("pre: cone_angle_is_inf_90" && light->GetConeAngle() < 90.0);

    lcamera->SetParallelProjection(0);
    // view angle is an aperture, but cone (or light) angle is between
    // the axis of the cone and a ray along the edge of the cone.
    lcamera->SetViewAngle(light->GetConeAngle() * 2.0);
    // initial clip=(0.1,1000). mNear>0, mFar>mNear);
    double mNearmin = (mFar - mNear) / 100.0;
    mNear = std::max(mNear, mNearmin);
    if (mFar < mNearmin)
    {
      mFar = 2.0 * mNearmin;
    }
    lcamera->SetClippingRange(mNear, mFar);
  }
  else
  {
    lcamera->SetParallelProjection(1);

    double minx, maxx, miny, maxy, minz, maxz;
    double orig[3] = { 0, 0, 0 };
    this->BoxNearFar(boundingBox, orig, vx, minx, maxx);
    this->BoxNearFar(boundingBox, orig, vup, miny, maxy);
    this->BoxNearFar(boundingBox, orig, dir, minz, maxz);

    double sizex, sizey;
    sizex = maxx - minx;
    sizey = maxy - miny;

    double realPos[3];
    realPos[0] = dir[0] * (minz - 1.0) + (minx + maxx) / 2.0 * vx[0] + (miny + maxy) / 2.0 * vup[0];
    realPos[1] = dir[1] * (minz - 1.0) + (minx + maxx) / 2.0 * vx[1] + (miny + maxy) / 2.0 * vup[1];
    realPos[2] = dir[2] * (minz - 1.0) + (minx + maxx) / 2.0 * vx[2] + (miny + maxy) / 2.0 * vup[2];

    lcamera->SetPosition(realPos);
    lcamera->SetFocalPoint(realPos[0] + dir[0], realPos[1] + dir[1], realPos[2] + dir[2]);
    double scale = (sizex > sizey ? sizex : sizey);
    lcamera->SetParallelScale(scale / 2.0);
    lcamera->SetClippingRange(1.0, 1.0 + maxz - minz);
  }
}

//------------------------------------------------------------------------------
// Description:
// Release graphics resources and ask components to release their own
// resources.
// \pre w_exists: w!=0
void vtkOpenGLShadowMapBakerPass::ReleaseGraphicsResources(vtkWindow* w)
{
  assert("pre: w_exists" && w != nullptr);
  this->Superclass::ReleaseGraphicsResources(w);

  if (this->FrameBufferObject != nullptr)
  {
    this->FrameBufferObject = nullptr;
  }

  this->ShadowMaps.clear();
  this->LightCameras.clear();
}
VTK_ABI_NAMESPACE_END
