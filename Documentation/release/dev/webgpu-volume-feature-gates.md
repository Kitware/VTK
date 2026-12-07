## WebGPU volume ray casting compiles out unused features

The WebGPU volume ray cast shader now tests its feature constants on their own before testing the
flags of a pass or a volume, so the code for features that no volume in the pass uses is removed
from the pipeline. Software adapters such as SwiftShader compile the whole shader before drawing,
and on SwiftShader the WebGPU volume tests now run about five times faster.
