# Settings shared by every webgpu configuration.
#
# Each configuration needs a file named for it - ctest_configure.cmake loads
# `configure_$ENV{CMAKE_CONFIGURATION}.cmake` - so the per-configuration files
# stay, and hold only what is specific to their platform.

# Where download_dawn.cmake puts the implementation.
get_filename_component(dawn_dir "${CMAKE_CURRENT_LIST_DIR}/../dawn" ABSOLUTE)
set(CMAKE_PREFIX_PATH "${dawn_dir}")

# Build what uses Dawn's extensions, such as sharing textures with other graphics
# APIs, and check VTK's declarations of them against the Dawn downloaded above.
set(VTK_USE_DAWN_WEBGPU ON CACHE BOOL "")

# Compile the shaders from Slang too, with the SlangKit that download_slangkit.cmake unpacks. The
# platform files set SlangKit_DIR, because the Linux archive keeps its libraries in lib64. The wasm
# configurations build the WebGPU backend without Slang, so the WGSL shaders stay covered.
get_filename_component(slangkit_dir "${CMAKE_CURRENT_LIST_DIR}/../slangkit" ABSOLUTE)
set(VTK_USE_SLANG ON CACHE BOOL "")
