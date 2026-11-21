## Readers notice changes to their array selections

Some readers did not re-execute when the user changed which arrays to load.
`vtkAVSucdReader`, `vtkMFIXReader`, `vtkH5PartReader` and `vtkTRUCHASReader`
changed their selections in `Set...ArrayStatus()` without marking themselves
modified, so changing which arrays to load after an update read nothing new;
`vtkNetCDFUGRIDReader` and `vtkOpenVDBReader` ignored changes made through
their selection objects, including the Python mapping
(`selection["Temp"] = False`). These readers now observe their
`vtkDataArraySelection`s and are modified by any change to them, as
`vtkXMLReader` and many other readers already were.
