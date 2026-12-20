// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkSSAOPass.h"
#include "vtkMath.h"
#include "vtkObjectFactory.h"

#include <random>

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkSSAOPass);

//------------------------------------------------------------------------------
void vtkSSAOPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "Radius: " << this->Radius << endl;
  os << indent << "KernelSize: " << this->KernelSize << endl;
  os << indent << "Bias: " << this->Bias << endl;
  os << indent << "Blur: " << (this->Blur ? "On" : "Off") << endl;
  os << indent << "DepthFormat: " << this->DepthFormat << endl;
  os << indent << "VolumeOpacityThreshold: " << this->VolumeOpacityThreshold << endl;
  os << indent << "IntensityScale: " << this->IntensityScale << endl;
  os << indent << "IntensityShift: " << this->IntensityShift << endl;
}

//------------------------------------------------------------------------------
void vtkSSAOPass::Render(const vtkRenderState*)
{
  // VTK_DEPRECATED_IN_9_8_0 Remove this warning and WarnedAboutMissingImplementation. It helps
  // subclasses written for VTK 9.7 find the class of the backend to derive from.
  if (!this->WarnedAboutMissingImplementation)
  {
    vtkWarningMacro(<< "Nothing is rendered: the rendering backends implement vtkSSAOPass. "
                       "Create it with vtkSSAOPass::New(), and derive subclasses from the "
                       "class of a backend, such as vtkOpenGLSSAOPass or vtkWebGPUSSAOPass.");
    this->WarnedAboutMissingImplementation = true;
  }
}

//------------------------------------------------------------------------------
void vtkSSAOPass::ComputeKernel()
{
  std::uniform_real_distribution<float> randomFloats(0.0, 1.0);
  std::default_random_engine generator;

  this->Kernel.resize(3 * this->KernelSize);

  for (unsigned int i = 0; i < this->KernelSize; ++i)
  {
    float sample[3] = { randomFloats(generator) * 2.f - 1.f, randomFloats(generator) * 2.f - 1.f,
      randomFloats(generator) };

    // reject the sample if not in the hemisphere
    if (vtkMath::Norm(sample) > 1.0)
    {
      i--;
      continue;
    }

    // more samples closer to the point
    float scale = i / static_cast<float>(this->KernelSize);
    scale = 0.1f + 0.9f * scale * scale; // lerp
    vtkMath::MultiplyScalar(sample, scale);

    this->Kernel[3 * i] = sample[0];
    this->Kernel[3 * i + 1] = sample[1];
    this->Kernel[3 * i + 2] = sample[2];
  }
}
VTK_ABI_NAMESPACE_END
