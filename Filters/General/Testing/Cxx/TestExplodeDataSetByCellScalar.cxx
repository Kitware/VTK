// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkCellData.h"
#include "vtkDataSetAttributes.h"
#include "vtkDataSetTriangleFilter.h"
#include "vtkExplodeDataSet.h"
#include "vtkGeometryFilter.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkNew.h"
#include "vtkPartitionedDataSetCollection.h"
#include "vtkPolyData.h"
#include "vtkStringFormatter.h"
#include "vtkTestUtilities.h"
#include "vtkUnstructuredGrid.h"
#include "vtkXMLImageDataReader.h"

#include <iostream>

namespace
{
// Splits the input by its cell scalars, and checks that each material is one
// partitioned dataset named after its value. With checkParts, also checks that
// each part has the type of the input and only the points of its cells.
bool TestSplit(vtkDataSet* input, unsigned int nbMaterials, bool checkParts)
{
  vtkNew<vtkExplodeDataSet> split;
  split->SetInputDataObject(input);
  split->SetInputArrayToProcess(
    0, 0, 0, vtkDataObject::FIELD_ASSOCIATION_CELLS, vtkDataSetAttributes::SCALARS);
  split->Update();
  vtkPartitionedDataSetCollection* output = split->GetOutput();
  if (output->GetNumberOfPartitionedDataSets() != nbMaterials)
  {
    std::cerr << "Output has " << output->GetNumberOfPartitionedDataSets()
              << " partitioned datasets instead of " << nbMaterials << std::endl;
    return false;
  }
  for (unsigned int cc = 0; cc < nbMaterials; ++cc)
  {
    auto block = vtkDataSet::SafeDownCast(output->GetPartition(cc, 0));
    if (!block || (checkParts && !block->IsA(input->GetClassName())))
    {
      std::cerr << "Output " << cc << " is not a " << input->GetClassName() << std::endl;
      return false;
    }
    double r[2];
    block->GetCellData()->GetScalars()->GetRange(r);
    auto blockname = std::string("Material_") + vtk::to_string(static_cast<int>(r[0]));
    auto name = output->GetMetaData(cc)->Get(vtkCompositeDataSet::NAME());
    if (name == nullptr || blockname != name)
    {
      std::cerr << "Mismatched block names" << std::endl;
      return false;
    }
    if (checkParts && block->GetNumberOfPoints() == input->GetNumberOfPoints())
    {
      std::cerr << "Output " << cc << " has all the points of the input" << std::endl;
      return false;
    }
  }
  return true;
}
}

int TestExplodeDataSetByCellScalar(int argc, char* argv[])
{
  char* fname = vtkTestUtilities::ExpandDataFileName(argc, argv, "Data/waveletMaterial.vti");
  vtkNew<vtkXMLImageDataReader> reader;
  reader->SetFileName(fname);
  if (!reader->CanReadFile(fname))
  {
    std::cerr << "Error: Could not read " << fname << ".\n";
    delete[] fname;
    return EXIT_FAILURE;
  }
  reader->Update();
  delete[] fname;

  vtkImageData* image = reader->GetOutput();
  double range[2];
  image->GetCellData()->GetScalars()->GetRange(range);
  unsigned int nbMaterials = range[1] - range[0] + 1;

  vtkNew<vtkDataSetTriangleFilter> triangulate;
  triangulate->SetInputData(image);
  triangulate->Update();
  vtkUnstructuredGrid* grid = triangulate->GetOutput();

  vtkNew<vtkGeometryFilter> geom;
  geom->SetInputData(grid);
  geom->MergingOff();
  geom->Update();

  if (!TestSplit(image, nbMaterials, false) || !TestSplit(grid, nbMaterials, true) ||
    !TestSplit(geom->GetOutput(), nbMaterials, true))
  {
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
