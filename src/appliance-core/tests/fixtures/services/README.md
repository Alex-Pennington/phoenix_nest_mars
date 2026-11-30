Service tables for the core's tests, in the format of greybeard-ale
`docs/services.md`. `amateur.json` is the public amateur table as that document
ships it. `mars.json` has the MARS table's structure with made-up values only:
the real MARS values are restricted and never enter a repo. Tests copy these
files into a temporary directory and pass it as `--services-dir`.

`mars.json` carries the two optional identity columns, `messages.originator_prefix`
("MARS STATION") and `messages.channel_designator` ("MMM"), the words of the public
traffic samples. `amateur.json` carries neither, so it is the table that loads
without them (docs/api.md, compose_form, "Where the identity defaults come from").

`amateur.json` lists `ale` in `messages.automatic_modes`: the ALE answer under a
standing grant (docs/api.md, "standing_prepare, standing_off"). It is the one
column where it departs from the table greybeard-ale ships, until that table lists
`ale` too.
