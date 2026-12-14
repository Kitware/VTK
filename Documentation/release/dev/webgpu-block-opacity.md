# WebGPU composite block opacity

WebGPU now applies composite block opacity independently of block color overrides.
Parent and per-block opacity overrides replace the actor's opacity, including
when the actor is fully transparent. Blocks without overrides follow actor
opacity changes, including when actors share a mapper. Scalar and texture alpha
still multiply the material opacity. Both WGSL and Slang shaders support this
behavior.
