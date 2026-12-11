## Bug journal

2026-12-11 · Alex · Gangleri startup fails with ``--amateur-words: no table for service `amateur```.

Reproduce locally by loading a service table with `75S`, `D0S`, and `C12800US` through `Services::from_texts`.

The payload validator introduced in `60c1afa` accepts only 110A names. A valid Appendix D or C entry causes the parser to reject the whole table, so startup settings cannot resolve the service. The controller table expansion reported in the brief exposed the mismatch.

The baseline rejected both the mixed-family table and the full 99-mode table. With the controller's pattern, both load in order, and the malformed and duplicate entries still fail. The services, table-check, payload submission, and SIS controller tests all pass. Closed 2026-12-11.
