// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "HDFWriterDistributedTestUtilities.h"
#include "vtkStringFormatter.h"
#include <cstdlib>
#include <utility>

using namespace HDFWriterDistributedTestUtilities;

int TestHDFWriterCompositeMixedConfigs(int argc, char* argv[])
{
  std::vector<Configuration> configs;
  // Mixed UG/PolyData leaves, including unbalanced partitions
  for (const auto composite : { CompositeType::Multiblock, CompositeType::PDC })
  {
    for (const auto external :
      { ExternalType::Composite, ExternalType::Partitions, ExternalType::Time,
        static_cast<ExternalType>(ExternalType::Time | ExternalType::Distributed),
        static_cast<ExternalType>(ExternalType::Time | ExternalType::Composite),
        static_cast<ExternalType>(ExternalType::Time | ExternalType::Partitions),
        static_cast<ExternalType>(ExternalType::Composite | ExternalType::Distributed),
        static_cast<ExternalType>(ExternalType::Partitions | ExternalType::Distributed),
        static_cast<ExternalType>(ExternalType::Time | ExternalType::Partitions |
          ExternalType::Composite | ExternalType::Distributed) })
    {
      for (const auto mesh : { StaticMeshType::NoStatic, StaticMeshType::Static })
      {
        Configuration config;
        config.Name = std::string("mixed_") + (composite == CompositeType::PDC ? "pdc" : "mb") +
          "_external_" + vtk::to_string(static_cast<int>(external)) +
          (mesh == StaticMeshType::Static ? "_static" : "");
        config.Types = { DataType::UnstructuredGrid, DataType::PolyData };
        config.PartitionCounts = composite == CompositeType::PDC ? std::vector<uint8_t>{ 0, 3, 2 }
                                                                 : std::vector<uint8_t>{};
        config.Composite = composite;
        config.External = external;
        config.Temporal = TemporalType::Temporal;
        config.StaticMesh = mesh;
        configs.push_back(std::move(config));
      }
    }
  }
  return RunDistributedConfigurations(argc, argv, std::move(configs)) ? EXIT_SUCCESS : EXIT_FAILURE;
}
