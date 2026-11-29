## Particle tracers: unique particle ids with reinjection

With `ForceReinjectionEveryNSteps`, `vtkParticleTracer`, `vtkParticlePathFilter` and
`vtkStreaklineFilter` gave a reinjected particle the same `ParticleId` as the particle injected
from the same seed before it, while both were alive. `vtkTemporalPathLineFilter`, which builds
its trails from `ParticleId`, then joined different particles into one trail, and
`vtkParticlePathFilter` did the same with its own paths. In parallel, particles from the same seed
could also be lost when they moved between ranks.

Every injected particle now gets its own `ParticleId`, numbered from 0 at the start of each run.
`InjectedPointId` is still the index of the seed the particle came from, so use it to tell the
streaklines of different seeds apart.

The parallel tracers also no longer hang when particles move between ranks: the ranks could
disagree on whether to exchange particles again. And in parallel, `vtkParticlePathFilter` no longer
mixes up the points of different paths on a rank that receives paths after sending some away.
