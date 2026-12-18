## vtkParticlePathFilter keeps point arrays in MPI runs

`vtkParticlePathFilter` no longer mixes up point data arrays when paths move between ranks. The
received arrays were copied by position, but they arrive in another order whenever the input has
point arrays besides its vectors, which led to errors and a crash. They are now matched by name.
Ranks also no longer send each other empty polydata, which logged "No points read!" warnings.
