# Correct stereo eye rendering with WebGPU

The WebGPU backend now completes each eye's rendering before preparing the next,
so two-eye stereo types use the correct camera and include post-rasterization
props such as volumes. Image-composited stereo types require the separate GPU
composition change. CrystalEyes quad-buffer presentation remains unsupported.
