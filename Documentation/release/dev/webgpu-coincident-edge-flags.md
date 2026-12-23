# Edge flags of polygons with coincident points

When a polygon repeats a point, OpenGL and WebGPU drop the copies before triangulating it. The
edge that follows the copies now takes its edge flag from the last of them, where that edge
starts, instead of from the first. A hidden or visible edge after a repeated point now shows as
its flag says. On WebGPU, this applies to both the WGSL and the Slang shaders.
