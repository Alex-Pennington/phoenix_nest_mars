Service tables for a test station of the two-service shape: amateur and MARS,
both tables naming `keying.identity_file`. A test writes each identity file
itself; in this shape the MARS file holds the station's call and the amateur
file a different address (the call plus a digit). `amateur.json` is the shared
`../services/amateur.json`. `mars.json` is the shared `../services/mars.json`
with `keying.identity_file` set; it holds made-up values only, as that file
does. Tests copy these files into a temporary directory.
