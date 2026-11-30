# phoenix_nest_mars — Claude Code instructions

This repo is public. Keep host names, paths, calls and frequencies out of this file.

## Workflow

How work moves in this repo. The same six rules are in greybeard-ale's `CLAUDE.md`. Change both
together.

- **Done means deployed and tested, not merged.** An item is done when the core runs on the
  station and the one test command is green there (greybeard-ale `ROADMAP.md`, section 4.1).
  Deploy and test at dev weight on every host. Anything heavier needs Alex's word first.
- **One door.** Alex rules to the roadmap Owner. The Owner writes the ruling into `ROADMAP.md`.
  Every session reads it there. Do not paste a relayed "Alex says" into a message or a brief:
  point to the roadmap line.
- **Few coordinators.** One per repo, plus the owner of the test harness. Coordinators do not ask
  each other for approval.
- **Keep moving.** When an item is done, take the next item of the current stage without being
  told. Stop only for a question dialog.
- **One handoff.** End a session with `/wrap`, then one handoff note, in the folder greybeard-ale's
  `CLAUDE.md` names. Nowhere else.
- **Read the short page.** `ROADMAP.md` opens with "Where things stand". Read that and the current
  stage. Open the rest only for the item in hand.
