## Request keys made from Python run their producers only when the request changes

A `vtkInformationIntegerRequestKey` stores the request its producer ran for in the
output data object's information and runs the producer again only when a new
request differs. The value went under the key's `DataKey`, which only C++
subclasses set, so a request key made with `MakeKey` (from Python, through
`vtkmodules.util.keys`) recorded nothing and ran every algorithm it reached on
every update. `DataKey` now defaults to the key itself.

## New request and meta-data key types

- `vtkInformationStringVectorRequestKey` requests a vector of strings from
  upstream (the names of the arrays a consumer needs, say): it copies itself
  upstream during `REQUEST_UPDATE_EXTENT` and runs its producer again only when
  the strings requested change.
- `vtkInformationStringVectorMetaDataKey`, `vtkInformationIntegerVectorMetaDataKey`
  and `vtkInformationDoubleVectorMetaDataKey` copy themselves downstream during
  `REQUEST_INFORMATION`, as `vtkInformationDataObjectMetaDataKey` does, for
  meta-data that is a vector of strings, integers or doubles rather than a data
  object.

`vtkmodules.util.keys` names them (`StringVectorRequestKey`,
`StringVectorMetaDataKey`, `IntegerVectorMetaDataKey`, `DoubleVectorMetaDataKey`), and
its misspelled `DataaObjectKey` is now `DataObjectKey` (the old name is kept).

## A string vector key's copy replaces the value

`vtkInformationStringVectorKey::ShallowCopy` (which the pipeline uses to pass a key
on) set the strings one by one: a shorter value left the longer one's extra strings
in place, and no value left the old one. It now copies the whole value, or removes
it, as the integer and double vector keys do.
