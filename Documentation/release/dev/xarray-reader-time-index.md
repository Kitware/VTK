## vtkXArrayCFReader loads only the time step it reads

`vtkXArrayCFReader` now loads one time step at a time in every case, reads
the right step on time axes that start before 1970, and reports no time
steps for a dataset without time.
