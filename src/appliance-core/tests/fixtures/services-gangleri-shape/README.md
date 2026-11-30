Service tables for a test station of the two-service shape: amateur and MARS,
each table naming `keying.identity_file`, so each service has an address of
its own and the station's call can differ from both. `amateur.json` is the
shared `../services/amateur.json`. `mars.json` is the shared
`../services/mars.json` with `keying.identity_file` set; it holds made-up
values only, as that file does. Tests copy these files into a temporary
directory and point each service's identity file at a file of their own.
