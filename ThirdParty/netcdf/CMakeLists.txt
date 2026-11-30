vtk_third_party_extract(
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/update.sh"
  TAGS
    repo netcdf_repo
    tag  netcdf_tag
  VERSION_FROM_TAG
    tag  netcdf_version "^for/vtk-[0-9]*-([0-9\\.]+)$")

# The bundled netcdf_meta.h.in expects these. They are used by the Exodus
# library, through vtk_netcdf.h, to check the netcdf version and features.
if (netcdf_version MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
  set(netCDF_VERSION_MAJOR "${CMAKE_MATCH_1}")
  set(netCDF_VERSION_MINOR "${CMAKE_MATCH_2}")
  set(netCDF_VERSION_PATCH "${CMAKE_MATCH_3}")
endif ()

vtk_module_third_party(
  INTERNAL
    LICENSE_FILES
      "vtknetcdf/COPYRIGHT"
    SPDX_LICENSE_IDENTIFIER
      "BSD-3-Clause"
    SPDX_COPYRIGHT_TEXT
      "Copyright 2018 Unidata"
    SPDX_DOWNLOAD_LOCATION
      "git+${netcdf_repo}@${netcdf_tag}"
    VERSION
      "${netcdf_version}"
    STANDARD_INCLUDE_DIRS
  EXTERNAL
    PACKAGE NetCDF
    TARGETS NetCDF::NetCDF
    USE_VARIABLES NetCDF_HAS_PNETCDF NetCDF_HAS_PARALLEL4 NetCDF_HAS_PARALLEL
    STANDARD_INCLUDE_DIRS)

set(vtk_netcdf_has_pnetcdf FALSE)
set(vtk_netcdf_has_parallel4 FALSE)
set(vtk_netcdf_has_parallel FALSE)
if (VTK_MODULE_USE_EXTERNAL_vtknetcdf AND NetCDF_HAS_PARALLEL AND TARGET VTK::mpi)
  vtk_module_link(VTK::netcdf
    INTERFACE
      VTK::mpi)
  if (NetCDF_HAS_PNETCDF)
    set(vtk_netcdf_has_pnetcdf TRUE)
  endif()
  if (NetCDF_HAS_PARALLEL4)
    set(vtk_netcdf_has_parallel4 TRUE)
  endif()
  set(vtk_netcdf_has_parallel TRUE)
endif()

# set a property to let dependencies know that NetCDF has
# parallel API
set_property(GLOBAL
  PROPERTY
    "_vtk_netcdf_has_pnetcdf" "${vtk_netcdf_has_pnetcdf}")
set_property(GLOBAL
  PROPERTY
    "_vtk_netcdf_has_parallel4" "${vtk_netcdf_has_parallel4}")
set_property(GLOBAL
  PROPERTY
    "_vtk_netcdf_has_parallel" "${vtk_netcdf_has_parallel}")

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/vtk_netcdf.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/vtk_netcdf.h")

vtk_module_install_headers(
  FILES "${CMAKE_CURRENT_BINARY_DIR}/vtk_netcdf.h")
