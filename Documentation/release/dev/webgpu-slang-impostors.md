## Ray-cast spheres and tubes in the WebGPU Slang path

When the WebGPU backend renders with Slang, points drawn as spheres and lines drawn as tubes are
now ray cast. Each fragment intersects a sphere, or a cone segment with round ends, using SlangKit's
`slangkit_intersect` module, and shades the hit with its true normal, position and depth. Tubes
occlude one another where they cross and join smoothly along polylines, and spheres keep their
shape away from the view axis. Their screen size still follows the point size and line width of
the actor's property.
