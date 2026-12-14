## WebGPU: billboard text on the first frame

With WebGPU, the first frame of a scene with billboard text, such as grid axes
titles, came out without the text, and the frame was rejected by WebGPU's
validation. The renderer now also prepares its deep framebuffer when a prop turns
out to be translucent only once it has updated, and the placeholders it binds before
then are as big as the shaders require.
