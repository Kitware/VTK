## vtkHull gives correct results when threaded

`vtkHull` could place its planes too far inside the input when VTK was using a
threaded SMP backend, because threads overwrote each other's results. The hull
then cut through the input, and differed from run to run. This is now fixed.
