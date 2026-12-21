## Graph conversion to and from networkx handles more graphs

`from_networkx()` now converts string, boolean and half-precision
attributes, attributes that only some nodes or edges have, nodes without
edges, and multigraphs. Attributes it can't convert are skipped with a
warning. `to_networkx()` now converts string arrays.

Calling an algorithm on a data object that is also a sequence, such as
`vtkSimpleBondPerceiver()(molecule)`, now works, and a call whose algorithm
fails raises `RuntimeError`.
