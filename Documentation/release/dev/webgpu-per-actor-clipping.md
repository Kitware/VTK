# WebGPU clips each actor in its own model coordinates

Actors that share a WebGPU polydata or composite mapper now clip in their own model
coordinates. Previously the mapper kept one set of plane equations and updated it only when a
plane was modified, so all of these actors clipped with the transform of whichever actor updated
the planes. Moving an actor, or adding, removing or replacing a clipping plane without modifying
it, also left the previous planes in place. Each actor now keeps its own plane equations,
recomputed on every render and uploaded when they change.
