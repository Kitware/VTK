## VTK arrays in Python follow their number of tuples

The numpy view of an AOS or SOA array in Python now always has one value per
tuple, also after values are inserted into reserved space, after
`SetNumberOfTuples()` shrinks the array, and when an SOA array has reserved
more memory than it uses.
