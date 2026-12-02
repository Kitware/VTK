// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkPointGaussianMapper.h"

#include "vtkObjectFactory.h"
#include "vtkPiecewiseFunction.h"

//------------------------------------------------------------------------------
VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkPointGaussianMapper);

vtkCxxSetObjectMacro(vtkPointGaussianMapper, ScaleFunction, vtkPiecewiseFunction);
vtkCxxSetObjectMacro(vtkPointGaussianMapper, ScalarOpacityFunction, vtkPiecewiseFunction);

//------------------------------------------------------------------------------
vtkPointGaussianMapper::vtkPointGaussianMapper()
{
  this->ScaleArray = nullptr;
  this->ScaleArrayComponent = 0;
  this->OpacityArray = nullptr;
  this->OpacityArrayComponent = 0;
  this->SplatShaderCode = nullptr;

  this->ScaleFunction = nullptr;
  this->ScaleTableSize = 1024;

  this->ScalarOpacityFunction = nullptr;
  this->OpacityTableSize = 1024;

  this->ScaleFactor = 1.0;
  this->Emissive = 1;
  this->BoundScale = 3.0;
}

//------------------------------------------------------------------------------
vtkPointGaussianMapper::~vtkPointGaussianMapper()
{
  this->SetSHDegree1Array(nullptr);
  this->SetSHDegree2Array(nullptr);
  this->SetSHDegree3Array(nullptr);
  this->SetScaleArray(nullptr);
  this->SetOpacityArray(nullptr);
  this->SetRotationArray(nullptr);
  this->SetSplatShaderCode(nullptr);
  this->SetScalarOpacityFunction(nullptr);
  this->SetScaleFunction(nullptr);
}

//------------------------------------------------------------------------------
void vtkPointGaussianMapper::ShallowCopy(vtkAbstractMapper* mapper)
{
  this->Superclass::ShallowCopy(mapper);
  if (auto* source = vtkPointGaussianMapper::SafeDownCast(mapper))
  {
    this->SetScaleArray(source->GetScaleArray());
    this->SetScaleArrayComponent(source->GetScaleArrayComponent());
    this->SetScaleFunction(source->GetScaleFunction());
    this->SetScaleTableSize(source->GetScaleTableSize());
    this->SetScaleFactor(source->GetScaleFactor());
    this->SetOpacityArray(source->GetOpacityArray());
    this->SetOpacityArrayComponent(source->GetOpacityArrayComponent());
    this->SetScalarOpacityFunction(source->GetScalarOpacityFunction());
    this->SetOpacityTableSize(source->GetOpacityTableSize());
    this->SetRotationArray(source->GetRotationArray());
    this->SetAnisotropic(source->GetAnisotropic());
    this->SetEmissive(source->GetEmissive());
    this->SetSplatShaderCode(source->GetSplatShaderCode());
    this->SetBoundScale(source->GetBoundScale());
    this->SetLowpassMatrix(source->GetLowpassMatrix());
    this->SetSHDegree1Array(source->GetSHDegree1Array());
    this->SetSHDegree2Array(source->GetSHDegree2Array());
    this->SetSHDegree3Array(source->GetSHDegree3Array());
  }
}

//------------------------------------------------------------------------------
void vtkPointGaussianMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "SHDegree1Array: " << (this->SHDegree1Array ? this->SHDegree1Array : "(none)")
     << "\n";
  os << indent << "SHDegree2Array: " << (this->SHDegree2Array ? this->SHDegree2Array : "(none)")
     << "\n";
  os << indent << "SHDegree3Array: " << (this->SHDegree3Array ? this->SHDegree3Array : "(none)")
     << "\n";
  os << indent << "Scale Array: " << (this->ScaleArray ? this->ScaleArray : "(none)") << "\n";
  os << indent << "Scale Array Component: " << this->ScaleArrayComponent << "\n";
  os << indent << "Opacity Array: " << (this->OpacityArray ? this->OpacityArray : "(none)") << "\n";
  os << indent << "Opacity Array Component: " << this->OpacityArrayComponent << "\n";
  os << indent << "SplatShaderCode: " << (this->SplatShaderCode ? this->SplatShaderCode : "(none)")
     << "\n";
  os << indent << "ScaleFactor: " << this->ScaleFactor << "\n";
  os << indent << "Emissive: " << this->Emissive << "\n";
  os << indent << "OpacityTableSize: " << this->OpacityTableSize << "\n";
  os << indent << "ScaleTableSize: " << this->ScaleTableSize << "\n";
  os << indent << "BoundScale: " << this->BoundScale << "\n";
}
VTK_ABI_NAMESPACE_END
