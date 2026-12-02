// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkShaderProgram.h"
#include "vtkObjectFactory.h"

#include "vtkMatrix3x3.h"
#include "vtkMatrix4x4.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLShaderCache.h"
#include "vtkShader.h"
#include "vtkTransformFeedback.h"
#include "vtkTypeTraits.h"
#include "vtk_glad.h"
#include "vtksys/FStream.hxx"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <sstream>
#include <vtksys/SystemTools.hxx>

VTK_ABI_NAMESPACE_BEGIN
namespace
{

inline GLenum convertTypeToGL(int type)
{
  switch (type)
  {
    case VTK_CHAR:
      return GL_BYTE;
    case VTK_UNSIGNED_CHAR:
      return GL_UNSIGNED_BYTE;
    case VTK_SHORT:
      return GL_SHORT;
    case VTK_UNSIGNED_SHORT:
      return GL_UNSIGNED_SHORT;
    case VTK_INT:
      return GL_INT;
    case VTK_UNSIGNED_INT:
      return GL_UNSIGNED_INT;
    case VTK_FLOAT:
      return GL_FLOAT;
    case VTK_DOUBLE:
#ifdef GL_DOUBLE
      return GL_DOUBLE;
#else
      vtkGenericWarningMacro(<< "Attempt to use GL_DOUBLE when not supported");
      return 0;
#endif
    default:
      return 0;
  }
}

} // end anon namespace

typedef std::map<const char*, int, vtkShaderProgram::cmp_str>::iterator IterT;

vtkStandardNewMacro(vtkShaderProgram);

vtkCxxSetObjectMacro(vtkShaderProgram, VertexShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, FragmentShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, GeometryShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, ComputeShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, TessControlShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, TessEvaluationShader, vtkShader);
vtkCxxSetObjectMacro(vtkShaderProgram, TransformFeedback, vtkTransformFeedback);

vtkShaderProgram::vtkShaderProgram()
{
  this->VertexShader = vtkShader::New();
  this->VertexShader->SetType(vtkShader::Vertex);
  this->FragmentShader = vtkShader::New();
  this->FragmentShader->SetType(vtkShader::Fragment);
  this->GeometryShader = vtkShader::New();
  this->GeometryShader->SetType(vtkShader::Geometry);
  this->ComputeShader = vtkShader::New();
  this->ComputeShader->SetType(vtkShader::Compute);
  this->TessControlShader = vtkShader::New();
  this->TessControlShader->SetType(vtkShader::TessControl);
  this->TessEvaluationShader = vtkShader::New();
  this->TessEvaluationShader->SetType(vtkShader::TessEvaluation);

  this->TransformFeedback = nullptr;

  this->Compiled = false;
  this->NumberOfOutputs = 0;
  this->Handle = 0;
  this->VertexShaderHandle = 0;
  this->FragmentShaderHandle = 0;
  this->GeometryShaderHandle = 0;
  this->ComputeShaderHandle = 0;
  this->TessControlShaderHandle = 0;
  this->TessEvaluationShaderHandle = 0;
  this->Linked = false;
  this->Bound = false;

  this->FileNamePrefixForDebugging = nullptr;
}

vtkShaderProgram::~vtkShaderProgram()
{
  this->ClearMaps();
  if (this->VertexShader)
  {
    this->VertexShader->Delete();
    this->VertexShader = nullptr;
  }
  if (this->FragmentShader)
  {
    this->FragmentShader->Delete();
    this->FragmentShader = nullptr;
  }
  if (this->GeometryShader)
  {
    this->GeometryShader->Delete();
    this->GeometryShader = nullptr;
  }
  if (this->ComputeShader)
  {
    this->ComputeShader->Delete();
    this->ComputeShader = nullptr;
  }
  if (this->TessControlShader)
  {
    this->TessControlShader->Delete();
    this->TessControlShader = nullptr;
  }
  if (this->TessEvaluationShader)
  {
    this->TessEvaluationShader->Delete();
    this->TessEvaluationShader = nullptr;
  }
  if (this->TransformFeedback)
  {
    this->TransformFeedback->Delete();
    this->TransformFeedback = nullptr;
  }
  this->SetFileNamePrefixForDebugging(nullptr);
}

// Process the string, and return a version with replacements.
bool vtkShaderProgram::Substitute(
  std::string& source, const std::string& search, const std::string& replace, bool all)
{
  std::string::size_type pos = 0;
  bool replaced = false;
  while ((pos = source.find(search, pos)) != std::string::npos)
  {
    source.replace(pos, search.length(), replace);
    if (!all)
    {
      return true;
    }
    pos += replace.length();
    replaced = true;
  }
  return replaced;
}

// Process the string, and return a version with replacements.
bool vtkShaderProgram::Substitute(
  vtkShader* shader, const std::string& search, const std::string& replace, bool all)
{
  if (!shader)
  {
    return false;
  }
  std::string source = shader->GetSource();
  bool replaced = vtkShaderProgram::Substitute(source, search, replace, all);
  if (!replaced)
  {
    return false;
  }
  shader->SetSource(source);
  return true;
}

template <class T>
bool vtkShaderProgram::SetAttributeArray(
  const char* name, const T& array, int tupleSize, NormalizeOption normalize)
{
  if (array.empty())
  {
    this->Error = "Refusing to upload empty array for attribute " + std::string(name) + ".";
    return false;
  }
  int type = vtkTypeTraits<typename T::value_type>::VTKTypeID();
  return this->SetAttributeArrayInternal(name, &array[0], type, tupleSize, normalize);
}

bool vtkShaderProgram::AttachShader(const vtkShader* shader)
{
  if (shader->GetHandle() == 0)
  {
    this->Error = "Shader object was not initialized, cannot attach it.";
    return false;
  }
  if (shader->GetType() == vtkShader::Unknown)
  {
    this->Error = "Shader object is of type Unknown and cannot be used.";
    return false;
  }

  if (this->Handle == 0)
  {
    GLuint handle_ = glCreateProgram();
    if (handle_ == 0)
    {
      this->Error = "Could not create shader program.";
      return false;
    }
    this->Handle = static_cast<int>(handle_);
    this->Linked = false;
  }

  if (shader->GetType() == vtkShader::Vertex)
  {
    if (this->VertexShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->VertexShaderHandle));
    }
    this->VertexShaderHandle = shader->GetHandle();
  }
  else if (shader->GetType() == vtkShader::Fragment)
  {
    if (this->FragmentShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->FragmentShaderHandle));
    }
    this->FragmentShaderHandle = shader->GetHandle();
  }
  else if (shader->GetType() == vtkShader::Geometry)
  {
// only use GS if supported
#ifdef GL_GEOMETRY_SHADER
    if (this->GeometryShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->GeometryShaderHandle));
    }
    this->GeometryShaderHandle = shader->GetHandle();
#else
    this->Error = "Geometry shaders are not supported in this build of VTK";
    return false;
#endif
  }
  else if (shader->GetType() == vtkShader::Compute)
  {
// only use CS if supported
#ifdef GL_COMPUTE_SHADER
    if (this->ComputeShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->ComputeShaderHandle));
    }
    this->ComputeShaderHandle = shader->GetHandle();
#else
    this->Error = "Compute shaders are not supported in this build of VTK";
    return false;
#endif
  }
  else if (shader->GetType() == vtkShader::TessControl)
  {
// only use TCS if supported
#ifdef GL_TESS_CONTROL_SHADER
    if (this->TessControlShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->TessControlShaderHandle));
    }
    this->TessControlShaderHandle = shader->GetHandle();
#else
    this->Error = "Tessellation shaders are not supported in this build of VTK";
    return false;
#endif
  }
  else if (shader->GetType() == vtkShader::TessEvaluation)
  {
// only use TES if supported
#ifdef GL_TESS_EVALUATION_SHADER
    if (this->TessEvaluationShaderHandle != 0)
    {
      glDetachShader(
        static_cast<GLuint>(this->Handle), static_cast<GLuint>(this->TessEvaluationShaderHandle));
    }
    this->TessEvaluationShaderHandle = shader->GetHandle();
#else
    this->Error = "Tessellation shaders are not supported in this build of VTK";
    return false;
#endif
  }
  else
  {
    this->Error = "Unknown shader type encountered - this should not happen.";
    return false;
  }

  glAttachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
  this->Linked = false;
  return true;
}

bool vtkShaderProgram::DetachShader(const vtkShader* shader)
{
  if (shader->GetHandle() == 0)
  {
    this->Error = "Shader object was not initialized, cannot attach it.";
    return false;
  }
  if (shader->GetType() == vtkShader::Unknown)
  {
    this->Error = "Shader object is of type Unknown and cannot be used.";
    return false;
  }
  if (this->Handle == 0)
  {
    this->Error = "This shader prorgram has not been initialized yet.";
  }

  switch (shader->GetType())
  {
    case vtkShader::Vertex:
      if (this->VertexShaderHandle != shader->GetHandle())
      {
        Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->VertexShaderHandle = 0;
        this->Linked = false;
        return true;
      }
    case vtkShader::Fragment:
      if (this->FragmentShaderHandle != shader->GetHandle())
      {
        this->Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->FragmentShaderHandle = 0;
        this->Linked = false;
        return true;
      }
    case vtkShader::Geometry:
#ifdef GL_GEOMETRY_SHADER
      if (this->GeometryShaderHandle != shader->GetHandle())
      {
        this->Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->GeometryShaderHandle = 0;
        this->Linked = false;
        return true;
      }
#else
      this->Error = "Geometry shaders are not supported in this build of VTK";
      return false;
#endif
    case vtkShader::Compute:
#ifdef GL_COMPUTE_SHADER
      if (this->ComputeShaderHandle != shader->GetHandle())
      {
        this->Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->ComputeShaderHandle = 0;
        this->Linked = false;
        return true;
      }
#else
      this->Error = "Compute shaders are not supported in this build of VTK";
      return false;
#endif
    case vtkShader::TessControl:
#ifdef GL_TESS_CONTROL_SHADER
      if (this->TessControlShaderHandle != shader->GetHandle())
      {
        this->Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->TessControlShaderHandle = 0;
        this->Linked = false;
        return true;
      }
#else
      this->Error = "Tessellation control shaders are not supported in this build of VTK";
      return false;
#endif
    case vtkShader::TessEvaluation:
#ifdef GL_TESS_EVALUATION_SHADER
      if (this->TessEvaluationShaderHandle != shader->GetHandle())
      {
        this->Error = "The supplied shader was not attached to this program.";
        return false;
      }
      else
      {
        glDetachShader(static_cast<GLuint>(this->Handle), static_cast<GLuint>(shader->GetHandle()));
        this->TessEvaluationShaderHandle = 0;
        this->Linked = false;
        return true;
      }
#else
      this->Error = "Tessellation evaluation shaders are not supported in this build of VTK";
      return false;
#endif
    case vtkShader::Unknown:
    default:
      return false;
  }
}

void vtkShaderProgram::ClearMaps()
{
  for (IterT i = this->UniformLocs.begin(); i != this->UniformLocs.end(); ++i)
  {
    free(const_cast<char*>(i->first));
  }
  this->UniformLocs.clear();
  for (IterT i = this->AttributeLocs.begin(); i != this->AttributeLocs.end(); ++i)
  {
    free(const_cast<char*>(i->first));
  }
  this->AttributeLocs.clear();
  this->UniformGroupMTimes.clear();
  // Relinking resets all uniforms to their defaults and may move locations, so
  // the cached last-uploaded values are no longer valid.
  this->UniformValueCache.clear();
}

bool vtkShaderProgram::UniformValueChanged(int location, const void* data, std::size_t nbytes)
{
  if (location < 0)
  {
    // This method is only called by the `SetUniform*(int location, ...) overloads which
    // already early-return if location == -1 before calling this method. The skip convention
    // is right if a future caller misses that check so it doesn't accidentally call a glUniform*
    // on an invalid location.
    return false;
  }
  if (location >= static_cast<int>(this->UniformValueCache.size()))
  {
    this->UniformValueCache.resize(location + 1);
  }
  const auto* bytes = static_cast<const unsigned char*>(data);
  std::vector<unsigned char>& cached = this->UniformValueCache[location];
  if (cached.size() == nbytes && std::equal(cached.begin(), cached.end(), bytes))
  {
    return false;
  }
  cached.assign(bytes, bytes + nbytes);
  return true;
}

void vtkShaderProgram::SetUniformGroupUpdateTime(int gid, vtkMTimeType tm)
{
  this->UniformGroupMTimes[gid] = tm;
}

vtkMTimeType vtkShaderProgram::GetUniformGroupUpdateTime(int gid)
{
  auto it = this->UniformGroupMTimes.find(gid);
  if (it == this->UniformGroupMTimes.end())
  {
    return 0;
  }
  return it->second;
}

bool vtkShaderProgram::Link()
{
  if (this->Linked)
  {
    return true;
  }

  if (this->Handle == 0)
  {
    this->Error = "Program has not been initialized, and/or does not have shaders.";
    return false;
  }

  // clear out the list of uniforms used
  this->ClearMaps();

#ifndef GL_ES_VERSION_3_0
  // bind the outputs if specified
  if (this->NumberOfOutputs)
  {
    for (unsigned int i = 0; i < this->NumberOfOutputs; i++)
    {
      // this naming has to match the bindings
      // in vtkOpenGLShaderCache.cxx
      std::ostringstream dst;
      dst << "fragOutput" << i;
      glBindFragDataLocation(static_cast<GLuint>(this->Handle), i, dst.str().c_str());
    }
  }
#endif

  GLint isCompiled;
  glLinkProgram(static_cast<GLuint>(this->Handle));
  glGetProgramiv(static_cast<GLuint>(this->Handle), GL_LINK_STATUS, &isCompiled);
  if (isCompiled == 0)
  {
    GLint length(0);
    glGetProgramiv(static_cast<GLuint>(this->Handle), GL_INFO_LOG_LENGTH, &length);
    if (length > 1)
    {
      char* logMessage = new char[length];
      glGetProgramInfoLog(static_cast<GLuint>(this->Handle), length, nullptr, logMessage);
      this->Error = logMessage;
      delete[] logMessage;
    }
    return false;
  }
  this->Linked = true;
  ++this->LinkCount;
  return true;
}

bool vtkShaderProgram::Bind()
{
  if (this->FileNamePrefixForDebugging != nullptr && this->FileNamePrefixForDebugging[0] != 0)
  {
    const char* exts[5] = {
      "VS.glsl",
      "TCS.glsl",
      "TES.glsl",
      "GS.glsl",
      "FS.glsl",
    };
    vtkShader* shaders[5] = { this->VertexShader, this->TessControlShader,
      this->TessEvaluationShader, this->GeometryShader, this->FragmentShader };
    std::string sources[5] = {};
    for (int cc = 0; cc < 5; cc++)
    {
      sources[cc] = shaders[cc]->GetSource();
      std::string fname = this->FileNamePrefixForDebugging;
      fname += exts[cc];
      if (vtksys::SystemTools::FileExists(fname))
      {
        vtksys::ifstream ifp(fname.c_str());
        assert(ifp);
        std::string source((std::istreambuf_iterator<char>(ifp)), std::istreambuf_iterator<char>());
        shaders[cc]->SetSource(source);
      }
      else
      {
        vtksys::ofstream ofp(fname.c_str());
        ofp << shaders[cc]->GetSource();
      }
    }
    if (!this->CompileShader())
    {
      // fallback to previous source code.
      vtkWarningMacro(<< "Falling back to last working source code");
      for (int cc = 0; cc < 5; cc++)
      {
        shaders[cc]->SetSource(sources[cc]);
      }
    }
  }
  if (!this->Linked && !this->Link())
  {
    return false;
  }

  glUseProgram(static_cast<GLuint>(this->Handle));
  this->Bound = true;
  return true;
}

// return 0 if there is an issue
int vtkShaderProgram::CompileShader()
{
  if (!this->GetVertexShader()->GetSource().empty() && !this->GetVertexShader()->Compile())
  {
    this->ReportShaderError(this->GetVertexShader());
    return 0;
  }
  if (!this->GetFragmentShader()->GetSource().empty() && !this->GetFragmentShader()->Compile())
  {
    this->ReportShaderError(this->GetFragmentShader());
    return 0;
  }
  if (!this->GetGeometryShader()->GetSource().empty() && !this->GetGeometryShader()->Compile())
  {
    this->ReportShaderError(this->GetGeometryShader());
    return 0;
  }
  if (!this->GetGeometryShader()->GetSource().empty() &&
    !this->AttachShader(this->GetGeometryShader()))
  {
    vtkErrorMacro(<< this->GetError());
    return 0;
  }
  if (!this->GetComputeShader()->GetSource().empty())
  {
    if (!this->GetComputeShader()->Compile())
    {
      this->ReportShaderError(this->GetComputeShader());
      return 0;
    }
    if (!this->AttachShader(this->GetComputeShader()))
    {
      vtkErrorMacro(<< this->GetError());
      return 0;
    }

    if (!this->Link())
    {
      vtkErrorMacro(<< "Links failed: " << this->GetError());
      return 0;
    }

    this->Compiled = true;
    return 1;
  }
  if (!this->GetTessControlShader()->GetSource().empty())
  {
    if (!this->GetTessControlShader()->Compile())
    {
      this->ReportShaderError(this->GetTessControlShader());
      return 0;
    }
    if (!this->AttachShader(this->GetTessControlShader()))
    {
      vtkErrorMacro(<< this->GetError());
      return 0;
    }
  }
  if (!this->GetTessEvaluationShader()->GetSource().empty())
  {
    if (!this->GetTessEvaluationShader()->Compile())
    {
      this->ReportShaderError(this->GetTessEvaluationShader());
      return 0;
    }
    if (!this->AttachShader(this->GetTessEvaluationShader()))
    {
      vtkErrorMacro(<< this->GetError());
      return 0;
    }
  }
  if (!this->AttachShader(this->GetVertexShader()))
  {
    vtkErrorMacro(<< this->GetError());
    return 0;
  }
  if (!this->AttachShader(this->GetFragmentShader()))
  {
    vtkErrorMacro(<< this->GetError());
    return 0;
  }

  // Setup transform feedback:
  if (this->TransformFeedback)
  {
    this->TransformFeedback->BindVaryings(this);
  }

  if (!this->Link())
  {
    vtkErrorMacro(<< "Links failed: " << this->GetError());
    return 0;
  }

  this->Compiled = true;
  return 1;
}

void vtkShaderProgram::Release()
{
  glUseProgram(0);
  this->Bound = false;
}

void vtkShaderProgram::ReleaseGraphicsResources(vtkWindow* win)
{
  this->Release();

  if (this->Compiled)
  {
    this->DetachShader(this->VertexShader);
    this->DetachShader(this->FragmentShader);
    this->DetachShader(this->GeometryShader);
    this->DetachShader(this->ComputeShader);
    this->DetachShader(this->TessControlShader);
    this->DetachShader(this->TessEvaluationShader);
    this->VertexShader->Cleanup();
    this->FragmentShader->Cleanup();
    this->GeometryShader->Cleanup();
    this->ComputeShader->Cleanup();
    this->TessControlShader->Cleanup();
    this->TessEvaluationShader->Cleanup();
    this->Compiled = false;
  }

  vtkOpenGLRenderWindow* renWin = vtkOpenGLRenderWindow::SafeDownCast(win);
  if (renWin && renWin->GetShaderCache()->GetLastShaderBound() == this)
  {
    renWin->GetShaderCache()->ClearLastShaderBound();
  }

  if (this->Handle != 0)
  {
    glDeleteProgram(this->Handle);
    this->Handle = 0;
    this->Linked = false;
  }

  if (this->TransformFeedback)
  {
    this->TransformFeedback->ReleaseGraphicsResources();
  }
  this->Modified();
}

bool vtkShaderProgram::EnableAttributeArray(const char* name)
{
  GLint location = static_cast<GLint>(this->FindAttributeArray(name));
  if (location == -1)
  {
    this->Error = "Could not enable attribute " + std::string(name) + ". No such attribute.";
    return false;
  }
  glEnableVertexAttribArray(location);
  return true;
}

bool vtkShaderProgram::DisableAttributeArray(const char* name)
{
  GLint location = static_cast<GLint>(this->FindAttributeArray(name));
  if (location == -1)
  {
    this->Error = "Could not disable attribute " + std::string(name) + ". No such attribute.";
    return false;
  }
  glDisableVertexAttribArray(location);
  return true;
}

#define BUFFER_OFFSET(i) (reinterpret_cast<char*>(i))

bool vtkShaderProgram::UseAttributeArray(const char* name, int offset, size_t stride,
  int elementType, int elementTupleSize, NormalizeOption normalize)
{
  GLint location = static_cast<GLint>(this->FindAttributeArray(name));
  if (location == -1)
  {
    this->Error = "Could not use attribute (does not exist) ";
    this->Error += name;
    return false;
  }
  glVertexAttribPointer(location, elementTupleSize, convertTypeToGL(elementType),
    normalize == Normalize ? GL_TRUE : GL_FALSE, static_cast<GLsizei>(stride),
    BUFFER_OFFSET(offset));
  return true;
}

bool vtkShaderProgram::SetUniformi(const char* name, int i)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformi(location, i);
}

bool vtkShaderProgram::SetUniformi(int location, int i)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, &i, sizeof(i)))
  {
    glUniform1i(location, static_cast<GLint>(i));
  }
  return true;
}

bool vtkShaderProgram::SetUniformf(const char* name, float f)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformf(location, f);
}

bool vtkShaderProgram::SetUniformf(int location, float f)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, &f, sizeof(f)))
  {
    glUniform1f(location, static_cast<GLfloat>(f));
  }
  return true;
}

bool vtkShaderProgram::SetUniformMatrix(const char* name, vtkMatrix4x4* matrix)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformMatrix(location, matrix);
}

bool vtkShaderProgram::SetUniformMatrix(int location, vtkMatrix4x4* matrix)
{
  if (location == -1)
  {
    return false;
  }
  float data[16];
  for (int i = 0; i < 16; ++i)
  {
    data[i] = matrix->Element[i / 4][i % 4];
  }
  if (this->UniformValueChanged(location, data, sizeof(data)))
  {
    glUniformMatrix4fv(location, 1, GL_FALSE, data);
  }
  return true;
}

bool vtkShaderProgram::SetUniformMatrix3x3(const char* name, float* matrix)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformMatrix3x3(location, matrix);
}

bool vtkShaderProgram::SetUniformMatrix3x3(int location, float* matrix)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, matrix, 9 * sizeof(float)))
  {
    glUniformMatrix3fv(location, 1, GL_FALSE, matrix);
  }
  return true;
}

bool vtkShaderProgram::SetUniformMatrix4x4(const char* name, float* matrix)
{
  return this->SetUniformMatrix4x4v(name, 1, matrix);
}

bool vtkShaderProgram::SetUniformMatrix4x4(int location, float* matrix)
{
  return this->SetUniformMatrix4x4v(location, 1, matrix);
}

bool vtkShaderProgram::SetUniformMatrix4x4v(const char* name, int count, float* matrix)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformMatrix4x4v(location, count, matrix);
}

bool vtkShaderProgram::SetUniformMatrix4x4v(int location, int count, float* matrix)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, matrix, count * 16 * sizeof(float)))
  {
    glUniformMatrix4fv(location, count, GL_FALSE, matrix);
  }
  return true;
}

bool vtkShaderProgram::SetUniformMatrix(const char* name, vtkMatrix3x3* matrix)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniformMatrix(location, matrix);
}

bool vtkShaderProgram::SetUniformMatrix(int location, vtkMatrix3x3* matrix)
{
  if (location == -1)
  {
    return false;
  }
  float data[9];
  for (int i = 0; i < 9; ++i)
  {
    data[i] = matrix->GetElement(i / 3, i % 3);
  }
  if (this->UniformValueChanged(location, data, sizeof(data)))
  {
    glUniformMatrix3fv(location, 1, GL_FALSE, data);
  }
  return true;
}

bool vtkShaderProgram::SetUniform1fv(const char* name, int count, const float* v)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniform1fv(location, count, v);
}

bool vtkShaderProgram::SetUniform1fv(int location, int count, const float* v)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, v, count * sizeof(float)))
  {
    glUniform1fv(location, count, static_cast<const GLfloat*>(v));
  }
  return true;
}

bool vtkShaderProgram::SetUniform1iv(const char* name, int count, const int* v)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  if (this->UniformValueChanged(location, v, count * sizeof(int)))
  {
    glUniform1iv(location, count, static_cast<const GLint*>(v));
  }
  return true;
}

bool vtkShaderProgram::SetUniform3fv(const char* name, int count, const float* f)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  if (this->UniformValueChanged(location, f, count * 3 * sizeof(float)))
  {
    glUniform3fv(location, count, (const GLfloat*)f);
  }
  return true;
}

bool vtkShaderProgram::SetUniform3fv(const char* name, int count, const float (*v)[3])
{
  return this->SetUniform3fv(name, count, reinterpret_cast<const float*>(v));
}

bool vtkShaderProgram::SetUniform4fv(const char* name, int count, const float* f)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniform4fv(location, count, f);
}

bool vtkShaderProgram::SetUniform4fv(int location, int count, const float* f)
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, f, count * 4 * sizeof(float)))
  {
    glUniform4fv(location, count, (const GLfloat*)f);
  }
  return true;
}

bool vtkShaderProgram::SetUniform4fv(const char* name, int count, const float (*v)[4])
{
  return this->SetUniform4fv(name, count, reinterpret_cast<const float*>(v));
}

bool vtkShaderProgram::SetUniform2f(const char* name, const float v[2])
{
  return this->SetUniform2fv(name, 1, v);
}

bool vtkShaderProgram::SetUniform2fv(const char* name, int count, const float* f)
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  if (this->UniformValueChanged(location, f, count * 2 * sizeof(float)))
  {
    glUniform2fv(location, count, (const GLfloat*)f);
  }
  return true;
}

bool vtkShaderProgram::SetUniform2fv(const char* name, int count, const float (*f)[2])
{
  return this->SetUniform2fv(name, count, reinterpret_cast<const float*>(f));
}

bool vtkShaderProgram::SetUniform3f(const char* name, const float v[3])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniform3f(location, v);
}

bool vtkShaderProgram::SetUniform3f(int location, const float v[3])
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, v, 3 * sizeof(float)))
  {
    glUniform3fv(location, 1, v);
  }
  return true;
}

bool vtkShaderProgram::SetUniform3f(const char* name, const double v[3])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniform3f(location, v);
}

bool vtkShaderProgram::SetUniform3f(int location, const double v[3])
{
  if (location == -1)
  {
    return false;
  }
  float tmp[3] = { static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]) };
  return this->SetUniform3f(location, tmp);
}

bool vtkShaderProgram::SetUniform4f(const char* name, const float v[4])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  return this->SetUniform4f(location, v);
}

bool vtkShaderProgram::SetUniform4f(int location, const float v[4])
{
  if (location == -1)
  {
    return false;
  }
  if (this->UniformValueChanged(location, v, 4 * sizeof(float)))
  {
    glUniform4fv(location, 1, v);
  }
  return true;
}

bool vtkShaderProgram::SetUniform2i(const char* name, const int v[2])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  if (this->UniformValueChanged(location, v, 2 * sizeof(int)))
  {
    glUniform2iv(location, 1, v);
  }
  return true;
}

bool vtkShaderProgram::SetUniform3uc(const char* name, const unsigned char v[3])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  float colorf[3] = { v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f };
  return this->SetUniform3f(location, colorf);
}

bool vtkShaderProgram::SetUniform4uc(const char* name, const unsigned char v[4])
{
  GLint location = static_cast<GLint>(this->FindUniform(name));
  if (location == -1)
  {
    this->Error = "Could not set uniform (does not exist) ";
    this->Error += name;
    return false;
  }
  float colorf[4] = { v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f, v[3] / 255.0f };
  return this->SetUniform4f(location, colorf);
}

bool vtkShaderProgram::SetAttributeArrayInternal(const char* name, void* buffer, int type,
  int tupleSize, vtkShaderProgram::NormalizeOption normalize)
{
  if (type == -1)
  {
    this->Error = "Unrecognized data type for attribute ";
    this->Error += name;
    return false;
  }
  GLint location = static_cast<GLint>(this->FindAttributeArray(name));
  if (location == -1)
  {
    this->Error = "Could not set attribute (does not exist) ";
    this->Error += name;
    return false;
  }
  const GLvoid* data = static_cast<const GLvoid*>(buffer);
  glVertexAttribPointer(location, tupleSize, convertTypeToGL(type),
    normalize == Normalize ? GL_TRUE : GL_FALSE, 0, data);
  return true;
}

int vtkShaderProgram::FindAttributeArray(const char* cname)
{
  if (cname == nullptr || !this->Linked)
  {
    return -1;
  }

  GLint loc = -1;

  IterT iter = this->AttributeLocs.find(cname);
  if (iter == this->AttributeLocs.end())
  {
    loc = glGetAttribLocation(static_cast<GLuint>(Handle), static_cast<const GLchar*>(cname));
    const char* allocStr = strdup(cname);
    this->AttributeLocs.insert(std::make_pair(allocStr, static_cast<int>(loc)));
  }
  else
  {
    loc = iter->second;
  }
  return loc;
}

int vtkShaderProgram::FindUniform(const char* cname)
{
  if (cname == nullptr || !this->Linked)
  {
    return -1;
  }

  GLint loc = -1;

  IterT iter = this->UniformLocs.find(cname);
  if (iter == this->UniformLocs.end())
  {
    loc = static_cast<int>(glGetUniformLocation(static_cast<GLuint>(Handle), (const GLchar*)cname));
    const char* allocStr = strdup(cname);
    this->UniformLocs.insert(std::make_pair(allocStr, static_cast<int>(loc)));
  }
  else
  {
    loc = iter->second;
  }
  return loc;
}

bool vtkShaderProgram::IsUniformUsed(const char* cname)
{
  int result = this->FindUniform(cname);

  if (result == -1 && !this->Linked)
  {
    vtkErrorMacro("attempt to find uniform when the shader program is not linked");
  }
  return (result != -1);
}

//------------------------------------------------------------------------------
bool vtkShaderProgram::IsAttributeUsed(const char* cname)
{
  int result = this->FindAttributeArray(cname);

  if (result == -1 && !this->Linked)
  {
    vtkErrorMacro("attempt to find attribute when the shader program is not linked");
  }
  return (result != -1);
}

//------------------------------------------------------------------------------
void vtkShaderProgram::ReportShaderError(vtkShader* shader)
{
  int lineNum = 1;
  std::istringstream stream(shader->GetSource());
  std::stringstream sstm;
  std::string aline;
  while (std::getline(stream, aline))
  {
    sstm << lineNum << ": " << aline << "\n";
    lineNum++;
  }
  vtkErrorMacro(<< sstm.str());
  vtkErrorMacro(<< shader->GetError());
}

//------------------------------------------------------------------------------
void vtkShaderProgram::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "FileNamePrefixForDebugging: "
     << (this->FileNamePrefixForDebugging ? this->FileNamePrefixForDebugging : "(null)") << endl;
}
VTK_ABI_NAMESPACE_END
