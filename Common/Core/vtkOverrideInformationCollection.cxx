// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkOverrideInformationCollection.h"
#include "vtkObjectFactory.h"

VTK_ABI_NAMESPACE_BEGIN
vtkOverrideInformationCollection* vtkOverrideInformationCollection::New()
{
  // Don't use the object factory macros. vtkObjectFactory::CreateInstance creates this
  // collection to choose an override, so asking the factory for one never ends when
  // VTK_ALL_NEW_OBJECT_FACTORY is on.
  vtkOverrideInformationCollection* ret = new vtkOverrideInformationCollection;
  ret->InitializeObjectBase();
  return ret;
}

void vtkOverrideInformationCollection::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}
VTK_ABI_NAMESPACE_END
