# Record why classes are not marshalled

`Utilities/Marshalling/ignore_reasons.json` now records why a class listed in
`ignore.txt` is not marshalled, using a short reason code such as
`is-internal`, `needs-accessors` or `blocked-by-superclass`, and an optional
note. `marshal_macro_annotate_headers.py --test` validates the file against
`ignore.txt`, and `--update` drops entries for classes that are no longer
ignored. Tools that report marshalling coverage, such as the VTK.wasm
website, can use it to tell classes that will never be serialized from the
remaining work.
