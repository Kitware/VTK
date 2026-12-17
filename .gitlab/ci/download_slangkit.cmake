cmake_minimum_required(VERSION 3.13)

# Input variables.
set(slangkit_version "0.1.0")
# The release of the SlangKit repository that holds the archives.
set(slangkit_release "snapshot-20261218-a26cc9e")

# Where the SlangKit repository lives. Its releases publish one install tree
# per platform, named `SlangKit-<version>-<platform>`. When the repository
# moves, change this line. Setting `VTK_CI_SLANGKIT_URL`, for example as a
# CI/CD variable, to a directory that holds the same files takes precedence
# and needs no commit: a mirror, a package registry or a `file://` directory.
set(slangkit_repository "https://github.com/sankhesh/SlangKit")

set(slangkit_url "${slangkit_repository}/releases/download/${slangkit_release}")
if (NOT "$ENV{VTK_CI_SLANGKIT_URL}" STREQUAL "")
  set(slangkit_url "$ENV{VTK_CI_SLANGKIT_URL}")
endif ()

if ("$ENV{CMAKE_CONFIGURATION}" MATCHES "windows" AND
    "$ENV{CMAKE_CONFIGURATION}" MATCHES "x86_64")
  set(slangkit_platform "windows-x86_64")
  set(slangkit_ext "zip")
  set(slangkit_hash "2e8b4bed7d90a81b125ece967b86beeafb8ba768673ea3fc28396c5a849f2fa0")
elseif ("$ENV{CMAKE_CONFIGURATION}" MATCHES "macos_arm64")
  set(slangkit_platform "macos-arm64")
  set(slangkit_ext "tar.gz")
  set(slangkit_hash "d83350faa670886ab0f9aef6c9877e56ad82c287be92f3899b332447f22e4d3d")
elseif ("$ENV{CMAKE_CONFIGURATION}" MATCHES "macos_x86_64")
  set(slangkit_platform "macos-x86_64")
  set(slangkit_ext "tar.gz")
  set(slangkit_hash "e232d1af1864edd7d0ad1de9630e2f966acfde7afb1a8ea661d38bd2a1932b5f")
elseif ("$ENV{CMAKE_CONFIGURATION}" MATCHES "fedora" AND
        "$ENV{CMAKE_CONFIGURATION}" MATCHES "x86_64")
  set(slangkit_platform "linux-x86_64")
  set(slangkit_ext "tar.gz")
  set(slangkit_hash "195880e5d7079ec11a7d775a182ce9a2f1da43009dfd02dc7eb7a1212f0df00a")
else ()
  message(FATAL_ERROR "Unknown platform for SlangKit")
endif ()

set(slangkit_name "SlangKit-${slangkit_version}-${slangkit_platform}")
set(slangkit_file "${slangkit_name}.${slangkit_ext}")

# Download the file. The hash is of the archive, so it holds for any source.
file(DOWNLOAD
  "${slangkit_url}/${slangkit_file}"
  ".gitlab/${slangkit_file}"
  STATUS download_status
  EXPECTED_HASH "SHA256=${slangkit_hash}")

# Check the download status.
list(GET download_status 0 res)
if (res)
  list(GET download_status 1 err)
  message(FATAL_ERROR
    "Failed to download ${slangkit_file} from ${slangkit_url}: ${err}")
endif ()

# Extract the file.
execute_process(
  COMMAND
    "${CMAKE_COMMAND}"
    -E tar
    xf "${slangkit_file}"
  WORKING_DIRECTORY ".gitlab"
  RESULT_VARIABLE res
  ERROR_VARIABLE err
  ERROR_STRIP_TRAILING_WHITESPACE)
if (res)
  message(FATAL_ERROR
    "Failed to extract ${slangkit_file}: ${err}")
endif ()

# Move to a predictable prefix.
file(RENAME
  ".gitlab/${slangkit_name}"
  ".gitlab/slangkit")
