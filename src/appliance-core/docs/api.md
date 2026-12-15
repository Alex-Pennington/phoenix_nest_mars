# Local API

One JSON object per line over TCP on 127.0.0.1 (port 4100 unless
`--api-port` says otherwise). The same calls also answer over a WebSocket on
the web port: see "Web port" below. Every reply is one line with `"ok"`; on
`"ok": false` it also has `"error"`. Request values may be strings, numbers or
booleans; multi-line values are strings with `\n`.
A call that fails inside the core (its store stayed locked past its wait,
say) answers `{"ok":false,"error":"not done: <why>"}`; the connection and the
core go on, and the call may be sent again.

Every reply also ends with `"store_mode"`: `"real"`, or `"training"` when the
practice station answered it. Any request may carry `"expect_store"`
(`real` or `training`): when the store in force is the other one (another
screen turned training on or off), the call does nothing and is refused with
`store_mismatch: true`, `expected`, and `store_mode` naming the store in
force. `training` and `training_status` aren't held to it. The field is
taken off the request once it is checked, so no call sees it as one of its
own fields or settings.

## The contract file: api/core-api.json

`api/core-api.json` is this API as data: every command the core answers,
whether it only reads (`class: read`) or changes something
(`class: change`), the request fields that make a read a change
(`change_when`: `get` with `read`, `station_card` with `out`, `link_format`
with `format`, `tape_seal` with `send` or `out`; the field present at all,
whatever its value, makes the request a change), and, for some
commands, every field of the reply with its type. This page stays the prose;
clients, their tests and the round-trip harness load the file instead of
retyping command names, read lists or reply fields.

`tests/test_core_api.cpp` holds the core to it: a command the core answers
and the file lacks fails, and so does one the file names and the core does
not answer; a declared reply is checked against the core's own reply on a
loopback pair, and a field the reply has and the file does not declare, a
required field it lacks, or a field of the wrong type fails. A command with
no `reply` entry has its reply unchecked so far. Every command classed `read`
is asked, in its read form, of a loopback station that holds traffic, a net,
a duty, a schedule, a book and cards, and the station's tables, files and
queue state must be the same after it; a read the station refuses fails too,
unless the test names why it cannot answer there. A command is classed `read`
only when its handler changes nothing; one that writes, queues, sends, keys,
tunes or runs a program the core does not know is a change. A command the
file does not know to be a read is listed as a change, so a read-only client
refuses it.

## What the Messages panel calls

| To show or do | Call |
|---|---|
| Station, modem and counts, refreshed every few seconds | `status` |
| The list of templates and procedures for a "new message" picker | `compose_templates` (once) |
| The form for the template the operator picked | `compose_form` |
| The guidance while the operator types | `compose_check` (on each change, or on a short pause) |
| "What goes here?" beside a field, or "help me word this" | `compose_advise` |
| Send | `compose_send` |
| Messages waiting to go, in sending order, then those written and waiting for their key | `queue` |
| Whether a sent message has reached `written` (and later `sent` or `failed`) | `get` or `queue`, polled: see "Following a message" under "list, get" |
| The activity log, new lines only | `log` with `after` |
| A message's history and body | `list`, `get` |
| Any level-zero form (setup, book, channels, schedules, bundles, keymasters, tapes, backups) | `form_list`, `form_get`, `form_check`, `form_submit` |
| The y dialog that keys a written burst | `key_prepare` when it opens, `key_confirm` on the keyboard y, `key_cancel` on No or leaving it |
| The y dialog that turns an automatic mode on, and turning it off | `standing_prepare`, `key_confirm`, `key_cancel`; `standing_off` |
| The y dialog that places an ALE call, its state, and ending it | `ale_call_prepare`, `ale_call_confirm`, `ale_call_cancel`; `ale_calls`; `ale_call_release` |

`send`, `send_acp127`, `send_acp126`, `send_chat`, `parse_acp127` and
`parse_traffic` stay as they were for tools that build the envelope
themselves.

## First start: setup_status, setup_station

A box with no call (none in the settings, none set before) runs in setup
mode: the API port answers only these two calls until the call is given.

- `setup_status`: `setup_needed` (true or false), `call` once set, and `next`.
- `setup_station {call}`: sets the call, makes the station's keys and card,
  and starts the station on the same port. Returns `call`, `keys_made`,
  `fingerprint` and `card` (the card text to send). Refused once a call is set.

gale-term shows this as its first-run screen when `setup_needed` is true.
In setup mode the form calls below also answer, for the SETUP form only.

Once the call is set, the running station answers `setup_status` too, so a
screen can ask it on every load: `{ok:true, setup_needed:false, call, next}`,
`call` the station's own. It always names the real box, training on or off.
`setup_station` is refused on the running station, as before (`unknown cmd`
is never the answer to either).

## Web port: the operator screen (gale-web)

With `--web-port N` (off unless given; `4101` on the appliance) the core also
serves the kiosk screen, on 127.0.0.1 only, no TLS
(docs/gale-web-screens.md section 5):

- `GET /` and `GET /<file>`: gale-web's built files from `--web-root`
  (default `/opt/gale/web`); `/` is `index.html`. Content types for html, js,
  css, json, woff2, svg and png (others are `application/octet-stream`),
  `Cache-Control: no-cache`, `Connection: close`. No directory listing.
  404 for anything else: other methods, directories, missing files, hidden
  names (`.env`), `..` written plainly or %-encoded, bad %-escapes, and
  symlinks that lead out of the web root. A web root that isn't there yet
  only makes every file 404; the WebSocket still works.
- `GET /ws`: a WebSocket (RFC 6455, version 13). Each text frame is one
  request, the same JSON object as one line on the API port, answered by the
  same handler, one text frame per reply, in order. Fragmented messages,
  ping/pong and the close handshake work; frames from the client must be
  masked.
  - `rid`: put `"rid": <int>` in a request and the reply carries it back
    unchanged as its first member (`{"rid":7,"ok":true,...}`). A number stays
    a number, a string a string. The handler never sees `rid`. Without `rid`
    the frame goes to the handler exactly as sent. A reply with no `rid` is a
    push (none are sent yet: a screen polls, as "Following a message to
    `written`, `sent` or `failed`" says).
  - A call that waits on the station controller (`key_confirm`, `step_prepare`, `step_confirm`,
    `ale_call_prepare`, `ale_call_confirm`, `ale_call_release`;
    a bench key's `step_confirm` waits up to 160 s) is answered on a thread of its own when its
    request carries `rid`. The frames sent after it are answered while it waits, so a screen's
    `steps`, `status`, `receivers_status` or `channels_list` poll is not held behind it, and its
    reply comes when it is done, matched by its `rid`. It is still this socket's call: a y dialog
    or a step's token is bound to this socket as before. At most 4 wait at once on one socket;
    beyond that, and for any frame without `rid`, frames are answered one at a time, in order.
    On the API port a connection's lines are answered in order: a program that polls while it
    confirms polls on another connection.
  - Limits: 1 MiB per frame and per whole message (close 1009); binary
    frames close with 1003, bad UTF-8 with 1007, protocol errors with 1002.
    When the core stops, open sockets get close 1001.
- Who may connect: the `Host` header must be `127.0.0.1:N` or `localhost:N`
  (else 403), and a WebSocket's `Origin`, when sent, must be
  `http://127.0.0.1:N` or `http://localhost:N` (else 403). A browser always
  sends `Origin`. A request with no `Origin` is a local program, not a
  page: it is taken only when it comes from this box itself (a loopback
  peer) and refused with 403 from anywhere else.
- At most 32 connections at once (503 beyond that).
- In setup mode (no call yet) the screen's requests go through the setup
  calls above, so the first-run screen works in the kiosk too; when the call
  is set the port closes and reopens on the station (the screen reconnects).
- With `--loopback-pair` A's screen is on N and B's on N+1. The web port must
  not overlap the API port(s).

## Forms

Every document a box needs from level zero is entered by a form drawn from
a template (docs/forms.md). gale-term needs no code per form: it draws what
`form_get` returns and sends it back with `form_submit`. Field values go at
the top level of the request, beside `cmd` and `form`.

- `form_list {level}`: `forms`, each `id`, `title`, `summary`, `level_zero`,
  `order`, `origin` (`built in`, `edited here`, `from bundle NCS-A`) and
  `changed`. `level=zero` lists only level-zero forms.
- `form_get {form, <prefill key>}`: the form to draw. `title`, `summary`,
  `origin`, `prefilled` and `fields`, each with `key`, `label`, `kind`
  (`text`, `textblock`, `choice`, `yesno`, `time`, `pattern`), `mask`,
  `suffix`, `required`, `upper`, `secret`, `multi`, `nosend`, `fill`, `as`,
  `check`, `max`, `again`, `source`, `default`, `choices` (each `value`,
  `label`), `help` and `value`.
  A secret field never has a value; `has_value` says one is held. Also
  `fixed` (values the template sets, each `key`, `value`, to show the
  member), `actions` (each `cmd`, and `when`, `key=VALUE`, when the call
  depends on an answer) and `next_forms`. With the prefill key given
  (`name=P1` for CHANNEL), the fields are filled from what the station holds.
  How each answer reaches the call (docs/forms.md, the field words):
  - `nosend`: true when the field is checked but never sent to the call.
    A field with `again` (a passphrase typed twice) and the field an
    `actions` entry's `when` names aren't sent either.
  - `fill`: true when a blank answer takes the `default`. When false, a
    field left out takes the `default`, but one sent blank isn't sent
    and the call keeps what it holds.
  - `as`: only when the template sets it: the call's parameter the answer is
    sent under, instead of `key`.
- `form_check {form, fields...}`: `ready`, `problems`, each `field` and
  `problem` in plain words, and `filled`, each `field` whose answer the core
  will fill with its default for these answers, and that `value`. Changes nothing. Call it as the member types.
- `form_submit {form, fields...}`: checks, then runs the form's call. Returns
  `ok`, `form`, `action` (the call run), `error`, `problems` (nothing was
  run), `not_done` (stations a send missed), `next`, `next_forms` and
  `result`, the call's own reply.
- `form_template_get {form}`: `text`, `origin`, `builtin`, `changed`.
- `form_template_put {form, text}`: checks and keeps a template. `result` is
  `added`, `replaced` or `same`; a bad template returns `error` naming the
  line. In use at once.
- `form_template_reset {form}`: drops the local copy. `result`: `built in
  again`, or `removed` for a form that isn't built in.

## Guide

The operator guide (docs/guide.md). Every page comes with `lines`: the page
laid out for the 80x25 screen (title, text, keys, example, see also), ready
to draw. These answer in setup mode too, from the built-in pages.

- `guide_list`: `pages`, each `id`, `title`, `kind` (`start`, `screen`,
  `topic`, `form`, `type`), `origin` and `screens`.
- `guide_get {id}`: `found`, and `page` with `id`, `title`, `kind`, `help`
  (the key strip), `screens`, `keys` (each `key`, `what`), `text`,
  `example`, `see`, `origin` and `lines`.
- `guide_help {screen, type?}`: the page for `?` on that screen. With
  `type` on the compose screen, also `type`, that message type's page. A
  screen with no page yet gives the MAIN page with `found` false.
- `guide_start`: the walkthrough. `steps` (each `n`, `id`, `title`, `form`,
  `screen`, `how`, `done`), `done`, `of`, `next`, `next_title`,
  `next_screen`, and the START page.
- `help_ask {question, screen, thread?, choice?}`: GUIDE's Ask (greybeard-ale #167). Read only:
  it changes nothing on the station, keys nothing and sends no message. The
  `question` is what the operator typed. The `screen` is the snapshot gale-web
  took, as the JSON text of `{id, lines[], elements[{testid, text}]}` (a request
  is one flat object, so the lists ride in a string); any other member is
  dropped. The core builds the help runner's question from them (greybeard-guide-agent
  docs/protocol.md): `version` "1", `unit`, `asked_at` (UTC), `question`,
  `screen`, and `station` with `build`, `version`, `profile`, `language`,
  `services`, `emcon` (`on` or `off`), `radios`, `receivers` and `errors`, all
  from what the core holds, nothing else. It posts that to the runner and
  returns the runner's answer as it came: `ok`, `version`, `question_id`,
  `status` (`answered`, `refused` or `not-reachable`), `lines`, and `highlights`
  and `draft_issue` when the runner gave them. The runner not answering (not
  listening, no answer in time, or not an answer) is `status` `not-reachable`
  with no `lines`; the runner turning the question's shape down is `refused`
  with none: the words for both come from the language sheet. A call with no
  question, a snapshot without the shape, or no `help-unit` set is `ok` false
  with `error`, and nothing is sent. Ask keeps a conversation going
  (greybeard-ale #167, "Build both"): `thread` (optional, 1 to 64 of
  `A-Za-z0-9_-`) is the `thread` of the previous answer, and absent starts a
  new conversation; `choice` (optional, an integer 1 to 9) is the number the
  operator picked from the previous answer's `choices`, needs `thread`, and
  `question` then holds that choice's label. Both go to the runner when given;
  a `thread` or `choice` of another shape is `ok` false with `error` and
  nothing is sent. The runner's answer carries `thread` (on every `answered`;
  send it back with the next question) and, when the question was unclear,
  `choices` (1 to 9 of `{n, label}`, `n` in order from 1, `label` at most 120
  characters), and both reach the caller as the runner gave them. A call
  without them is as before. The core never puts message text, keys,
  recordings, frequencies, channel ids, call signs or serials in what it
  gathers; the screen's lines and elements go on as gale-web gave them, so
  gale-web leaves those out of the snapshot. Settings (appliance.conf, locked):
  `help-unit` (`alpha-NN`, `gangleri` or `har`; the core never sends its call),
  `help-runner` (`HOST:PORT`, default `127.0.0.1:7381`, POST `/ask`) and
  `help-timeout-s` (default 330, over the runner's own 300). While training is
  on, it answers as it does at other times (the facts are the real station's).
- `guide_page_get {id}`, `guide_page_put {text}`, `guide_page_reset {id}`:
  edit a written page, as `form_template_*` do for forms. A page holding a
  frequency is refused, and so is a FORM- or TYPE- id.

Every guide reply has `training`.

## Training

- `training {on:Y|N, reload:Y}` and `training_status`: `on`, `since`,
  `samples` (sample messages played in), `practice_station` (TRAIN-NCS) and
  `real` (`received`, `queued`, `written`, `unacked`,
  `unacked_not_receipted`, `emcon` of the real station; `written` is its messages in the outbox not keyed yet).
  These two are always answered by the real station.

While training is on, every other call is answered by the practice station
and its reply has `"training":true`. See docs/guide.md, Training mode. One
exception: `scanner_status` is read from the real station's scanner, because
the practice station has none (it answers with `"training":true` too). The
scanner's orders (`scanner_hold` and the rest) still go to the practice
station.

The channel table of record is the real station's (Station files, "The channel
table of record"): in training `channels_list` reads it from the real station's
controller, read only, beside the practice station's plan, and `channel_put` and
`channel_remove` are checked against it. `channels_reload` is refused: "training:
the station's channels are not reloaded in practice", and nothing is sent to the
controller.

The station's steps (Steps) are the real station's radio: every step call is refused in
training, "training: the station's steps are not taken in practice", and nothing is sent to the
controller.

The round-trip test (Round-trip test, below) keys the real radios. In training `roundtrip_status`
answers as it does outside training, from the real station's files and unit, and writes nothing.
`roundtrip_start` is refused, "training: the round-trip test keys the real radios and is not run in
practice", and nothing is written.

## status

`{"cmd":"status"}` →
`{"ok":true,"station":"AAR4XX","modem":"...","modem_ready":true,"modem_busy":false,"sending":"",
"queued":0,"sent":0,"acked":0,"failed":0,"received":0,"unacked":0,"held":0,"cancelled":0,
"overheard":0,"garbled":0,"acks_waiting":0,"frames_dropped":0,"emcon":false,
"receipted":0,"unacked_not_receipted":0,
"cap":{"per_hour":12,"used":0,"room":12,"resets_at":0,"covers":["parts_resend","bbs_auto"],
"sources":[{"source":"parts_resend","active":true,"per_hour":12,"used":0,"room":12,"resets_at":0},
{"source":"bbs_auto","active":false,"per_hour":12,"used":0,"room":12,"resets_at":0}]},"advisor":""}`

`unacked`, `held`, `cancelled`, `overheard`, `garbled` and `emcon` are
explained under "Working with MSC stations" below.

The counts by `state` are each message's link state. `unacked` is a Data
link count: messages of ours that got no frame ACK. Two counts are
Transport ("A receipt back: `receipted`", under `list, get`):

- `receipted`: messages of ours whose QSL receipt came back, whatever their
  state.
- `delivered` counts outgoing messages confirmed by 5066 ARQ. `sent` counts locally transmitted messages in that state.
- `unacked_not_receipted`: `unacked` messages with no receipt back. This is
  the count an operator acts on. A next-hop receipt stops retries of that copy.

`cap` is the airtime cap, for a status strip: one number for every source
of transmissions the operator doesn't press for one by one. Each source has
its own cap over a rolling hour (not a clock hour):

- `parts_resend`: the resend queue of asked-for parts
  (`--parts-resend-per-hour`, default 12; see parts_queue). Each send counts
  once, however many stations asked. Always active.
- `bbs_auto`: machine mode's automatic sends, answers and routed traffic
  (`auto_per_hour` in bbs_set, default 12; see BBS). Active only while
  machine mode is on.
- `keyed`: every burst the station controller (or gale-key, on `link = burst`)
  reported keyed in the hour: the operator's sends, automatic sends, ACKs and
  orderwires alike, each burst once. Its `per_hour` is the `keys_per_hour` of
  every service on this station that transmits, added up, and its `room` is what
  is left of each service's count, added up, because the controller counts each
  service on its own. A key of a service not on this station counts in `used`
  only. Listed only on a station with a controller (`--link controller`, or
  gale-key); always active there. The count is kept in the store, so it holds
  across a restart.

The top-level numbers are for the automatic sources (`parts_resend`, and
`bbs_auto` while active), bounded by `keyed` where it is listed, because no
automatic send goes once the controller's hourly count is used up:
- `per_hour`: the automatic sources' caps added up; with `keyed`, the smaller of
  that and `keyed`'s. 0 when a source has no cap (`--parts-resend-per-hour 0`)
  and there is no `keyed`; `room` is then -1. With `keyed`, an automatic source
  with no cap leaves `keyed`'s numbers.
- `used`: sends counted in the last hour, each once, whichever sources count it
  (a machine answer the controller keyed counts in both `bbs_auto` and `keyed`).
- `room`: how many more automatic sends may go now; with `keyed`, never more
  than `keyed`'s room.
- `resets_at`: Unix time the oldest counted send ages out of its hour and
  room opens again; 0 when nothing counts against the cap.

`sources` gives the same for each source, with `active`. Ordinary traffic the
operator sends, ACKs and orderwire have no per-hour cap of the core's own, but
their keys use up `keyed`'s room as the controller counts them.

`keyed` counts only the keys the core is told of: a result on the SIS socket
(confirm) or in `BURST.key.json`. A key the controller makes on its own (a
sounding, a link call, anything not handed down by the core) never reaches the
core, and the 5066 interface carries no count of it, so `keyed` leaves it out
and can show more room than the controller has. The controller's own count, and
its refusal ("the hourly cap"), decide.

`advisor` names the helper plugged in with `--advisor`, or is empty.

`services_unlocked` is true when the service tables were read with the root check lifted
(`--services-unlocked`): a test stand's tables, never a station's.

With the station book on, `status` also has `on_duty`, `net` (the open net) and
`next_net`, the scheduled net that matters now (see Net schedules), or null:

    "next_net":{"name":"TUESDAY NET","state":"upcoming","start":1795654800,"end":1795658400,"net":""}

`link` is greybeard-ale's link state, read from ale-scan's control socket
(`--link-socket`):

    "link":{"gate":true,"held":1,"source":"ale-scan","socket":"/run/user/1000/ale-scan.sock",
      "reachable":true,"error":"","polled_at":1795391434,"scanner":"scanning","plan":"day",
      "engine":true,"clock":"wwv","hold_window":0,"links_reported":true,
      "stations":[{"station":"AAR4XY","state":"linked","since":1795391434,"up":true}]}

- `gate`: messages wait for a link (`--link-gate`). `held`: how many wait now.
- `source` is empty when no socket is given; `reachable` and `error` say whether
  the last read worked.
- `scanner`, `plan`, `engine`, `hold_window` and `clock` come from ale-scan's own
  status. `clock` is `wwv` once WWV has set the clock, `host` before;
  `last_wwv_at` is when WWV last set it (0 if never), and `clock_note` says it in
  words ("set by WWV 17 min ago", or "not set by WWV yet: times come from this
  computer's clock"). The log says when the clock source changes. The core never
  shows ale-scan's channel list.
- `fitted`: false when no scanner is fitted to the station: the station
  controller's `scan_status` answers with no receiver that scans (as
  `station_health`'s `scanner` says). `why` then says "no scanner is fitted:
  the station controller's radio table has no receiver that scans", and
  `reachable` stays false: that is the station as built, not a fault. `fitted`
  is true otherwise, also before the controller has answered.
- `stations`: per-station links from ale-scan's `links` field
  (`[{"station","state","since"}]`, state linked, calling or down), agreed with
  greybeard-ale. ale-scan leaves the field out until its link controller exists;
  then `links_reported` is false, the list is empty, and `links_note` says "no
  link data from greybeard-ale yet". `tools/stub_ale_scan.py` sends the field.

`clock` is whether the station has a clock source: `{fitted, why?}`.
`fitted` is false, with `why` "no clock source is fitted: no scanner hears
WWV and no GPS is read", when no scanner is fitted (as `link.fitted`) and
neither the WWV clock file (`wwv-dir`'s `clock.json`) nor the GPS status file
(`gps-status`) is there. Then the times are this computer's own clock, which is
the station as built, not a fault. What set the clock is `station_health`'s
`clock`.

`tuner` is the LDG tuner daemon's status block, passed through unchanged
(`--tuner-socket`; see Tuner below and greybeard-ale docs/ldg-tuner.md 5.4):
`contract_rev`, `channel {ant_rx, ant_tx, recalled_on}`, `relays.antenna`,
`keyed`, `tx_locked`, `meter` and the rest. It is read at most once a second.
It is left out when no tuner socket is set or nothing answers on it.

`keying` says whether the core can hand a burst to the station controller
(see "Keying: the core asks the station controller" below). `controller` is
its state; `gale_key` carries the same value for one release:

    "keying":{"controller":"not answering","gale_key":"not answering","socket":"/run/gale-rx/control.sock",
      "why":"the station controller isn't running (no socket at /run/gale-rx/control.sock): nothing is keyed, bursts stay written",
      "standing":[],"held":0,"answers_written":0}

When the controller reports the key budget, `keying.key_cap` has
`per_hour`, `used`, `room` and `resets_at` (Unix seconds or zero when no
opening time is known). This counts controller keys. The top-level `cap`
still tracks the core's automatic-send budget.

- `controller`: `answering` (the last request had its reply), `busy` (the
  controller took the last request and hadn't answered within the timeout;
  with `why`), `not answering` (with `why`), `not asked yet`, or `none` (no
  station controller set up for this station: the loopback, STANAG 5066 and
  Appendix A links, and training).
- `gale_key`: kept for one release, the same as `controller` (the core never
  reaches gale-key: the controller orders it), except where no gale-key is
  fitted. `gale_key_fitted` is false when the radio table (`radio-table`) is
  read and no row's `ptt` is gale-key: the station controller keys every radio
  itself (Har's radio head, keyed by its own `draws-send`). `gale_key` is then
  `none` and `gale_key_why` says "no gale-key: the station controller keys this
  station's radios". With no station controller, `gale_key_fitted` is false and
  `gale_key` is `none`. Otherwise `gale_key_fitted` is true, also when the radio
  table can't be read. Read `controller` for the keying path's state;
  `gale_key_fitted` for whether a gale-key is there at all.
- `fitted`: the same as `gale_key_fitted` (whether a gale-key is fitted, not
  whether the station keys: `controller` says that), with `why` the
  controller's words as above and `gale_key_why` the reason none is fitted.
- `standing`: the standing modes on (`machine`, `routing`, `auto_qsl`, `ale`).
- `grants`: the controller's active standing grants as `{service, mode}`
  rows. Each row names the service that authorized that mode. An empty
  array means the controller reports no active grants. The field is
  omitted if the controller does not report it or the status is unavailable.
- `held`: y dialogs holding a token now.
- `standing_waiting`: standing grants and revokes the controller answered
  `busy: keyed` (gale-key is keying) that the core is still asking, in order:
  `{what: "grant"|"revoke", mode, service (a grant's), busy (answers so far),
  for_s, left_s (a grant: its y token's life left) | overdue (a revoke refused
  30 s or more)}`. See "Busy: asked again" under standing_prepare.
- `standing_failed`: `{mode, service, why}` for each mode whose last grant
  failed while the controller was busy (its y token ran out, or the controller
  refused it when asked again). A later grant or revoke of the mode clears it.
- `answers_written`: ACK and orderwire bursts in the outbox with no result
  yet. They key only under the standing mode `machine`.

`radio_channel` is the channel the radio is on, as the station controller
reports it (see Services). Clients read it here; the operator never types it:

    "radio_channel":{"label":"<LABEL>","service":"S","since":"2026-11-26T15:00:00Z","source":"controller"}

- `label`: the channel's designator. Never a frequency.
- `service`: the service of the channel plan's entry for `label`; null when
  the plan holds no channel by that name. `world` carries the same value for
  one release.
- `since`: when the controller set it, UTC.
- `source`: `controller`.
- `label`, `service` and `since` are null when the controller has not
  answered.

### Voice clips

`send_voice {to, service, profile, clip_b64}` queues a complete
pre-encoded voice clip and returns its message `id`. The service must
offer the selected profile. `codec2-700c` also requires the `1200S`
data bearer in the service's payload modes. The `melpe-600`,
`melpe-1200` and `melpe-2400` profiles set the corresponding digital
voice bearer. The key goes through the normal operator confirmation
and controller checks. Voice clips use non-ARQ and `sent` indicates a
local key result.

`voice_audio {id, from_sample, max_samples}` reads decoded speech for
a received message with a controller voice reception. The core resolves
the service and the controller's boot and sequence from that reception.
Offsets count samples, and the maximum request is 16,000 samples. The
reply carries base64 mono signed 16-bit PCM in `pcm`, plus `rate`,
`channels`, `seconds`, `next_sample` and `done`.

## Services

**Layers** (MIL-STD-187-721D, with the terms of MIL-STD-188-141B Appendix D, as
greybeard-ale #18 section 2 gives them):

The core holds three layers, and its route function stays apart from the Transport and
Application code that calls it.

- **Application.** Compose, the formats, the in-box, nets and machine mode. They call the route
  function, and they never decide a crossing.
- **Transport.** QSL receipts for whole messages, the resend queue and
  duplicates. Appendix D puts retransmission here, not in the network layer (D.5.2.5).
- **Network.** The core's Network layer is the station's networking controller (HFNC, 141B
  D.4.2). This section defines its address list, its routing table and its route function. It
  also covers link selection (which link controller carries the traffic), store and forward
  (D.4.2.3) and connectivity tracking (stations heard).
- **Below and beside.** Below the core is the station controller, the link controller (Data link
  and Physical; see Keying, below). Beside it are the service tables, network management and the
  station's data fill (D.4.4).

Stage 1 targets a table D-I Level 1 networking controller (D.4.2.6). It controls the radio
through the link controller, delivers to a named station, and does no automatic routing.
Stage 5 reaches Level 2: a static routing table, and store and forward. The core takes the
standard's structure and names, not its on-air protocols (no AME headers, CONEX or HNMP), and
MARS traffic stays in its own formats.

The station works one or more services, such as amateur and MARS. Each service is one network,
named by a service table (greybeard-ale `docs/services.md`). The core reads the table files
itself, under that document's loader contract, with no IPC to the loader. It is tested against
the fixture tables shipped by the loader's tests. The core names no service in code:
a service is valid when it has a table, and a value no table defines is refused, never treated
as MARS. Alex's hard rule stands: there is no forward or auto-copy route between services, ever.
**Routing is the only guard between services.** Nothing else refuses a message for its service.

A service row in `services_list` carries `voice_modes` in the order of
the optional `radio.voice_modes` list. It is empty when omitted. These
are configured permissions for the pre-encoded clips Compose offers.
`voice_clip_max_bytes` is the smaller of the core message-body cap and the current
operator SIS binding's MTU for that service. It is null until the binding supplies
an MTU. Compose checks this value before submitting a clip, and `send_voice` checks
the current limit again before writing the message to the outbox.

The tables have no sideband column: all digital traffic is USB. A table that still carries
`radio.default_sideband` is refused whole, "unknown key radio.default_sideband", as
greybeard-ale's `tools/services.py` refuses it.

- `services_list {}` returns `{ok, services[], worked[]}`, one entry per table, by name. The
  kiosk reads every per-service rule it shows from here, and names no service of its own. It
  shows this list and never edits it: the tables are shipped and locked. Each entry carries the
  table's columns that hold no frequency, and what the station makes of them now:

  ```
  {"service":"S","display_name":"D","worked":true,"can_turn_on":true,"transmit":true,
   "keys":true,"listen_only":false,"listen_only_without_call":true,
   "identity":true,"identity_found":true,"addresses":["CALL"],"own_error":null,
   "station_id":true,"id":{"interval_s":600,"margin_s":30,"form":"cw","wpm":20},
   "formats":["16L_P2P_FULL","...","PLAIN"],"encryption":false,"acks":"none","automatic_modes":[],
   "waveforms":["110a"],"trim":"auto_only","park_channel":"LABEL",
   "reference_old_s":259200,"names_private":true}
  ```

  - `worked`: the station works this service now. It is the table's `worked` and the
    operator's on/off together (the settings row `services`, below). `can_turn_on` is the
    table's `worked`: when false the operator can never turn the service on, and `worked` is
    false. `worked[]` at the top is the names of the services worked now.
  - `transmit`: the table's `transmit`, whether the service may transmit from this station.
    `keys`: whether a send of this service can key now: worked, `transmit`, and not
    `listen_only`.
  - `listen_only_without_call`: the table's rule; `listen_only`: that rule is in force now,
    because the service's identity file holds no call that matches its `call_pattern`.
  - `identity`: the table names an identity file (`identity_get` and `identity_set` work for
    the service); `identity_found`: the file is there; `addresses`: the calls in it;
    `own_error`: why the file could not be read, or null.
  - `station_id`: an ID goes out. `id` is the ID rule, `{interval_s, margin_s, form, wpm}`,
    or null when the service sends none.
  - `encryption`, `acks`, `automatic_modes` and `waveforms`: the table's columns.
  - `formats` lists the procedures the service may send after applying its format list and
    cipher lock, in the order `compose_templates` lists them (Format eligibility, below).
  - `trim`: the trim rule the scanner offers for this service (`auto_only`), or null for none.
  - `park_channel`: the label of the channel the radio rests on for the service, or null.
    A label, never a frequency.
  - `reference_old_s`: the table's `messages.reference_old_s`, the age in seconds (a whole
    number above 0) after which a reference item of this service is marked old on the screen.
    `names_private`: the table's `messages.names_private`, true when this service's names (its
    book's stations and nets) must never go out in a send of another service; the kiosk's
    names check reads it. Both are required columns of greybeard-ale `docs/services.md`: a
    table without either is refused whole, as the loader refuses it.
  - The table's optional `messages.originator_prefix` and `messages.channel_designator` are
    the service's identity on a composed message. They are not in this list.
    `compose_form`, "Where the identity defaults come from", says how they are read.
- **Each service's address on a send.** A message goes out under the address of its own
  service, the one the route function gives it. It never goes under another service's
  address or a station-wide one. That address fills every originator field:

  | Field | Where it is set |
  |---|---|
  | the PNA1 frame's `src` | `submit`, for every send, so the receiver shows it as the source |
  | the ACP 127 and 16L DE line (`originator`) | the compose default `$CALL` |
  | the FM line (`from`) and the MSGID signer (`msgid_from`) | `messages.originator_prefix`, if the table has one, then `$CALL` |
  | the ACP 126 call-up's DE (`net_callup`) | the call-up's service |
  | the ACK a station sends back for a frame | the address the frame was sent to |
  | CP's `ack\|ID` and `nack\|ID` for a CP chat | the address the chat was sent to |
  | an orderwire's source (`orderwire`) | the address of its service: `service` if given, else the book's for the station it goes to, else the service this station receives in |
  | a BBS machine command's answer (its `DE`) | the address the command was sent to |
  | the QSL receipt's from and receiving station (`qsl` with `send=Y`, and the BBS's automatic QSL) | the address of the service the receipt goes in, the message's own |

  The address comes from the service's table:
  - A table that names `keying.identity_file` gives the first address in that file (under
    GALE-DIR, or `--SERVICE-own-address`; `identity_get` and `identity_set` work on it), with
    any `@` taken off. The core reads the file at each send, so an `identity_set` counts for
    the next message.
  - A table with `keying.identity_file` null gives the station's call (`station`, the setting
    row and `setup_station`). That is the address of every service with no identity file of
    its own (see the station rows, above).

  A send of a service with no address of its own is refused, and nothing is queued:
  `refused: the S service has no address of its own: <what is missing>`, where what is missing
  is `its identity file NAME is not there`, `its identity file NAME holds no address`, or `this
  station has no call set`. No other service's address stands in for it.

  A frame, plain ACP 127 traffic or a CP chat sent to any of this station's addresses is this
  station's: the station's call, or any address in a service's identity file.
- **One keypair, one call.** The station has one keypair, and it belongs to one call: the
  station's call (`station_card`'s `station`, the same as `--station`). Its signature line
  `[SIG]` and its card name that call. So the keypair signs only in a service whose address
  (above) is that call. In a service whose address differs, a signature naming the keypair's
  call beside a DE, FM and frame source naming the service's address would cross services,
  so the core never sends one:
  - `compose_send` sends the message unsigned, and says why (`compose_send`, below).
  - The calls that send a document the keypair signs, seals or carries refuse the send in
    such a service, and nothing is queued: `refused: the S service's address A is not this
    station's keypair C; per-service keys are not built yet`. They are `card_send`,
    `bundle_send`, `tape_seal` and `net_tape` when they send, `parts_request`,
    `parts_resend` and `parts_queue_send`.
  - Where the service's address is the keypair's call, nothing changes.

  **Still to come: per-service keypairs.** Each service will have its own keypair, named by
  that service's address, and its `[SIG]` signer will be the service's address. Until it is
  built, a service whose address is not the station's call sends unsigned and sends no
  document signed or sealed by the station's keypair.
- **`service` on every record.** Every address-book entry (`book_put`, `book_get`,
  `book_list`, and a `service` column in `book_import`/`book_export`), routing rule
  (`route_list`, `route_set`), channel (`channels_list`, `channels_get_full`, `channel_put`) and
  message (`list`, `get`, the in-box row) carries `service`. A route's service is stored. A
  record with no service, or one that names no table, is refused. `book_put` and `channel_put`
  need `service`, and `book_import` takes `service` as the default for rows that name none
  (`world` is read for each, for one release). `appliance-cli channels add NAME FREQ --service S`.
- **A message's service.** A message takes the service of its destination's book entry. An
  address the book does not hold takes the `service` the operator picks at compose. A broadcast
  (ALL) is a Network-layer address (D.5.2.8), so it needs a network named with it: a broadcast
  with no `service` is refused. `send` and `compose_send` carry `service`. When it differs from the destination's,
  the send is refused as a crossing. A collective's members must all have the message's service.
- **Received traffic** takes the service of the channel it was heard on, by label, never by
  dial: the capture's sidecar (`CAPTURE.json`) `service`, else the channel plan's channel whose
  `label` or `name` is the sidecar's `label`, else none. A link that names no channel (loopback,
  STANAG 5066, Appendix A) gives its traffic the service `--rx-service S` names, or none.
  `--rx-service` applies to those links only; on `link = burst` or `controller` it is ignored,
  and the start says so.
- **Where the tables are.** `--services-dir DIR` (default `/etc/greybeard-ale/services`) is read
  once at start. A file not root's is refused; `--services-unlocked` lifts that on a test stand
  only. A refused file is said at start and the other services still load.
- **Channels belong to the link controller; the core keeps labels only** (Network; #18
  section 2, "What follows from the layers"). The channel table of record, with each channel's
  frequency and mode, is the station controller's (greybeard-ale
  `docs/station-controller.md`). The core's channel plan holds, per channel, only what needs no
  radio: `name` (the designator), `label`, `service`, `use`, `ant_rx`, `ant_tx` and `source`.
  The core never takes, serves, logs or reasons about a frequency or a mode, and never stores a
  new one. A plan file written before keeps its frequency and mode columns as they are: the core
  carries them over unchanged when it writes the file, never takes a new value for them and
  never serves them. Before it first writes such a file it keeps a copy beside it,
  `NAME.channels.pre-labels`.
  - **Departure, for this release: the tuner.** The LDG tuner daemon still learns the channel
    from the core: gale-rx sends the core `tuner_channel {channel}` after each tune, and the
    core forwards it to the daemon as `freq_hz` (greybeard-ale `tools/gale_rx.py`
    `tuner_follow`: "the forward through the core stays until the controller reaches the daemon
    itself"). So `tuner_channel` and `tuner_recall` keep reading a channel's frequency from that
    column, to the tuner's local socket only, as before (Tuner, below). Nothing else reads it.
    It is never taken from a client, so a channel added by label alone has none, and the tuner
    is not told it (`refused-range`). The departure ends when the station controller tells the
    tuner daemon the channel itself.
- **A send's channel.** Channel selection is the link controller's (D.4.2.8.2). The core passes
  the operator's pick down as a requirement and never sets the radio. `compose_send` and `send`
  take `channel`, a label of the message's service. Left out, the send uses the channel the
  controller reports the radio on, when that channel's service is the message's. On
  `compose_send`, `send_acp127` and `send_acp126` the label is `radio_channel`, because their
  `channel` is already the ACP 127 channel letters after VZCZC; `send` and `send_chat` take
  either name. With the station controller (`link = controller`) the controller chooses the
  channel itself: the radio's current channel when it is of the message's service, else the
  service's park channel. The core takes no channel then, and one given is refused: "the station
  controller chooses the channel". The y question shows the choice (Keying, below).
- **The routing table** follows D.4.2.1.1 and D.5.2.1.2. It has one entry per destination,
  and each entry also names the destination's service. Operator entries are kept, and nothing
  automatic ever overwrites them. Each `route_set` rule is an operator entry, and it is refused
  without its `service` or with an ALE address of another service; `route_list` gives `service`
  (and `world` for one release).
- **The one route function.** Every send path asks one function for its route: `send`,
  `compose_send`, `send_acp127`, `send_acp126`, `send_chat`, replies, `qsl` receipts,
  `retransmit`, net call-ups, BBS routing, machine answers, ACKs and orderwires, and the resend
  queue, `requeue` and `release`. `qsl` and `retransmit` carry the source message's service, and
  `reply_draft` gives it as `service`. A net call-up takes the request's `service`, else its
  channel's. `card_send`, `bundle_send`, `net_tape` and the parts calls take `service`, and
  `form_submit` passes its `service` to the call its form runs. The
  function is the only place a crossing is refused. A crossing is a message whose service differs
  from its destination's, its route's or its channel's. The refusal names both services, and the
  item is never rerouted or queued: `refused: crossing: an amateur message on a MARS channel
  (<LABEL>)`. Each send path has a test that refuses a crossing.
- **One send is one service.** Every send path checks the service's format list and cipher
  lock as it queues a message. Traffic whose service has no table waits queued, with the
  reason, and goes once the table is there; it is never failed for it.
- **A plain format.** The `PLAIN` procedure is the operator's text alone: no ACP 127 envelope, no
  MSC digest, no signature and no cipher. It is sent with link format `plain`. An ACP 201 chat line
  sent as plain text (a QSL receipt among them) ends with CR LF, as an orderwire does. A
  receiver cuts these lines only at a line end, or after a quiet spell, so two sent back to
  back without one would read as a single line. ACP 127 text ends at NNNN and CP's chat form
  at its `K DD-HHMMZ`, and both go as they are. `compose_templates`
  lists each procedure and template with the `services` it may go in, by Format eligibility,
  below.
- **Format eligibility.** The optional `messages.formats` column is an array of procedure ids
  from `compose_templates`. An unknown id or a value of the wrong type invalidates the whole
  table. If the column is absent, all formats pass the list check. An empty list allows none.
  With a list, the core offers and sends only listed procedures. A refusal names the format
  and service, for example `refused: PLAIN is not listed in messages.formats for the S service`.
  Raw text with no recognized procedure counts as `PLAIN`.
  The cipher lock always applies. With `messages.encryption` false and
  `"formats": ["16L_P2P_FULL", "ACP201_CHAT", "ACP127_CODRESS"]`, the core offers only
  full station-to-station 16L and chat. It refuses the listed codress format with
  `refused: ACP127_CODRESS is enciphered by definition; the S service is locked to plaintext`.
  ACP127_CODRESS is the one format enciphered by
  definition: its whole address is "contained only within the encrypted text" [1, para. 146.a].
  Plaindress shows its addresses outside the text [1, para. 144.a], and the core builds it
  unclassified only (ZNR UUUUU) [1, para. 222.a]. The ACP 126 plaindress and simple forms
  follow MARS traffic samples 43–45 and should be checked against ACP 126(C) [2].
  An ACP 201 chat line, the QSL receipt among them,
  is in plaindress or abbreviated plaindress format [3, para. 313]. The 16L forms come from
  the MARS traffic samples, and no publication on file defines them. EFTO is a security
  marking, not a format [4]: the core accepts UNCLAS traffic only. An enciphered message in a service locked to plaintext is still refused, whatever
  its format: `refused: the S service carries no enciphered traffic`. No format needs a mode
  that a table may lack, so the mode lock plays no part.
- **No station-wide transmit world.** A send carries its own service. The settings row
  `tx-world` and the keying file's `tx_world` retire.
- **The controller, not gale-key.** The core hands each message to greybeard-ale's station
  controller (greybeard-ale `docs/station-controller.md`) as a network message (D.4.2.8.3):
  the frame over STANAG 5066 SIS, unopened, with nothing else (decision D11, "lean SIS now",
  greybeard-ale #18). It never talks to gale-key (Keying, below). EMCON is the standard's "radio silence"
  (D.5.2.7, table D-IX), a network management setting.
  `radio_channel` in `status` is the controller's report of the radio's channel and its service.
  It is no longer a label the core was told.
- **`world` is an alias for `service` for one release.** A request carrying `world` and no
  `service` is read as `service`, and replies carry both. Carrying both with different values is
  refused. `both` is never a service. Every call takes it, and every call refuses a service
  with no table, the reads included: there is no call left that reads an old world mark. The
  files the core writes carry `service` only; a file written before (a book import, a bundle)
  is read with `world` as `service`.
- **The services worked.** The station works the services the settings row `services` names
  (Settings, below), each one a service whose table has `worked` true. A service turned off is
  still listed by `services_list`, with `worked` false, and its records stay. Until it is
  turned on again, every send of it is refused before the y, on every send path: `refused:
  the S service is off on this station`. Traffic of it already queued waits, with that reason,
  and goes when it is turned on. Traffic heard in it is still stored. Turning a service off or on
  is said to the station controller, which takes the service's channels out of the scan or puts
  them back (Keying, below).
- **Each service's identity and word log come from its table.** The identity file is the
  table's `keying.identity_file`, under GALE-DIR. The word log is the table's `data.word_log`
  folder: `<terminal>/` is the station's directory on the data store (`terminal-dir`, default
  GALE-DIR), and any other relative path is under GALE-DIR. Its day files are
  `words-YYYYMMDD.jsonl` in that folder. A host setting overrides either for one service:
  `--SERVICE-own-address FILE` and `--SERVICE-words PREFIX`, for any SERVICE with a table
  (`appliance-core --help` lists one line for each table it finds). A flag for a service with no
  table stops the core at start. A service whose table names no identity file has none: its
  calls are the station's own address (`own-address`).
- **Each service's LQA database comes from its table (Data link layer).** It is
  `lqa/lqa.sqlite` in the table's `data.store` folder, resolved as `data.word_log` is
  (`<terminal>/` under `terminal-dir`, any other relative path under GALE-DIR), the database
  greybeard-ale's `ale_records_station.sh lqa` keeps for that service. The station's own LQA
  database (`lqa-db`, greybeard-ale's `GALE_LQA`) stays where it is; its rows say their service
  in the `world` column. The core only reads them (`heard_stations`).
- **Automatic modes come from the table.** Whether routing, machine answers, auto-QSL or the
  ALE answer (`ale`) may run in a service is its table's `automatic_modes`; whether the core ACKs its traffic is its
  table's `acks` (`none`: never). An automatic send to a station of a service that does not
  allow the mode is refused: the station's service is its book entry's, else the service whose
  identity file or word log names its call. The standing grants and their refusals stay as they
  are until stage 5.

## compose_templates

`{"cmd":"compose_templates"}` →

```
{"ok":true,
 "procedures":[{"id":"16L_P2P_FULL","title":"16L station to station, full","summary":"...","available":true}, ...,
               {"id":"ACP127_CODRESS",...,"available":false,"why_not":"Codress needs a key: no key for today is loaded ..."}],
 "templates":[{"id":"GENADMIN_SIMPLE","title":"General admin message","summary":"...",
               "procedure":"16L_P2P_FULL","prec":"R","procedures":["16L_P2P_FULL", ...]}, ...]}
```

`procedure` and `prec` are what the traffic samples use for that template;
`procedures` lists every procedure the template may go in.
`services` on a procedure names the services it may go in, and on a template the
services any of its procedures may go in. Both apply the service's optional
`messages.formats` list and its cipher lock (Services, "Format eligibility").
Ids are the ones the samples' SOURCES.csv uses, and `parse_traffic` names
received messages the same way.

Templates: GENADMIN_SIMPLE, GENADMIN, GENADMIN_AMARS_MONTHLY, GENADMIN_AAR,
GENADMIN_CODE_GROUPS, AKNLDG, RI, RRI, RRI_PASTE_STRIPS, RRI_METAR,
MARSSTATUS, BARE_STRIP, COMSPOT, COMSPOT_NET_REPORT, COMSPOT_GST_NET_REPORT,
ORDER, WXOBS, SVC, FREE_FORM.

The templates carry no service's identity. The defaults that name the sender
come from the service's table, through `compose_form` (below, "Where the identity
defaults come from"), never from a word in code.

## compose_form

`{"cmd":"compose_form","template":"MARSSTATUS","service":"S"}` (add `"procedure"` to pick
another than the usual one) →

```
{"ok":true,"template":"MARSSTATUS","title":"Station status strip","summary":"...","procedure":"16L_P2P_ABBR",
 "fields":[{"key":"prec","label":"Precedence","kind":"prec","required":true,"default":"O",
            "hint":"How urgent it is: ...","example":"O","choices":["R","P","O","Z"]},
           {"key":"routing","label":"Addressees (heading line)","kind":"stations","required":true,"default":"",
            "hint":"...","example":"AAR4XY"},
           ...]}
```

Envelope fields come first, then the message's own. Every procedure but
chat ends its envelope with `wrap` ("Break lines at 69 characters", `yn`,
default `N`): N sends each line as written, as the traffic samples do; Y breaks
prose at 69 and refuses a strip that won't fit, since strips are never broken. `default` is already
filled in for this station and the current UTC time. `kind` says which input
fits:

| kind | input |
|---|---|
| `text`, `value` | one line (`value` is one strip field and may not hold `/`) |
| `lines`, `strips`, `addresses`, `metars`, `groups` | several lines |
| `call`, `stations` | one call sign; several, space separated |
| `address` | `RI/PLAIN NAME` or a plain name |
| `dtg`, `dtg_or_dash`, `ddhhmm`, `datetime` | `DDHHMMZ`; that or `-`; `DDHHMM`; `YYYYMMDDHHMMZ` |
| `choice`, `prec` | one of `choices` |
| `yn`, `number`, `state` | Y or N; digits; two letters |

### Where the identity defaults come from

Three defaults name the sender: `from` (the FM line), `msgid_from` (the MSGID
signer) and `channel` (the letters after VZCZC). They come from the table of the
request's `service`, from two optional columns in its `messages` group. No service
is named in code.

- `messages.originator_prefix`: the words before this station's call in the
  originator's designation. ACP 127(G) Annex B gives format line 6 as the
  originator: "Prosign FM; originator's designation", shown "by plain language,
  routing indicator, address group or call sign"; para 133 gives FM as the
  "Originator's sign". `from` and `msgid_from` default to the prefix, a space and
  the call. "The call" is the service's own address (Services, "Each service's address on a
  send"). A table without the column gives that address alone. The value is capital
  words of A-Z, 0-9 and `-`, one space between them, at most 32 characters, with no
  `/` (a `/` would split the FM line's RI from its plain name, and the MSGID
  line's fields). A table with any other value is refused whole.
- `messages.channel_designator`: the three letters after VZCZC, the "Station and
  Channel Designator" of ACP 127(G) para 112.a, which para 202.c.(1) puts after
  ZCZC in the transmission identification. `channel` defaults to it. A table
  without the column gives none. The value is three capital letters A-Z. A table
  with any other value is refused whole. The field is optional in every procedure.
  Left empty, the message goes with a bare VZCZC: no channel letters and no
  channel serial. 16L, ACP 126, ACP127_PLAINDRESS and ACP127_CODRESS all do this,
  and the core reads such a message back.

  **A departure from ACP 127(G).** Para 202.a says "A TI is required in the heading
  of each message". Para 131 makes the channel number part of the TI. The core
  sends ACP 127 with no TI letters when the service's table assigns no designator.
  The reading behind this is that a point-to-point circuit with no relay needs no TI
  letters. Paras 131 and 202.c.(1) are tape-relay rules: 202.c.(1) gives the TI for
  stations sending "into fully automatic relay stations". A service that works
  through relays assigns its designator in its table. The manual form (VV) still
  needs the letters, and the builder refuses a VV heading without them.

`compose_form` reads the table of `service`, and `$CALL` is that service's own
address. With no `service` there is no prefix and no channel, and `$CALL` is the
station's call, because a form named for no service is not yet a send. When the
named service has no address of its own, `compose_form`, `compose_check` and
`compose_send` refuse it with the reason (Services, "Each service's address on a
send"). A name with no table is refused, "no table for service
`NAME`". `compose_check`, `compose_send` and `compose_advise` fill a field the
draft leaves out from the same table: the request's `service`, or else the
service the route function gives the first station in `to_station`, as
`compose_send` works the message's service out.

## compose_check

`{"cmd":"compose_check","template":"MARSSTATUS","routing":"AAR4XY","town":"SPRINGFIELD", ...}`

Every key other than `cmd`, `template` and `procedure` is a field value. A
field left out takes its default; a field sent empty is empty. →

```
{"ok":true,"ready":false,"procedure":"16L_P2P_ABBR",
 "issues":[{"field":"county","level":"error","text":"County is empty.","fix":"Your county.","example":"GREENE"},
           {"field":"prec","level":"tip","text":"...","fix":"...","example":"R"}]}
```

`level` is `error` (must be fixed before it can be sent), `warning` (should
be looked at) or `tip`. `field` is empty for the message as a whole. Show
`text` and `fix` beside the field; `example` is a value that would be right
and can be offered as a one-tap fill. Following only the errors' examples
makes every template ready (tests/test_compose.cpp).

When there are no errors, the reply has `"ready":true`, `"preview"` (the
whole message as it will go, serials shown as 1), `"to_station"`, `"to_targets"`
(the calls it goes to over the air) and `"prec"`.

With the station book, compose understands its names:

- `to_station` may be a book name: a tactical name goes to its station's call,
  and a collective sends one copy to each of its stations. When `to_station`
  is empty, the first of the routing indicators or called stations is looked
  up the same way, so CALLS IRONSIDE goes to the call the book gives
  IRONSIDE. A tip says where it goes; a collective member the book doesn't have
  gets a warning and goes as written.
- CALLS NET (or ALL), with no `to_station`, is the whole net: one broadcast to
  `ALL`, which every station takes and none acks.
- A TO, INFO or FM line with a plain name and no routing indicator gets the
  book's RI for that name (IRONSIDE becomes RXXXB/IRONSIDE), with a tip.

What the checks catch, in plain words: empty required fields; bad
date-time groups and times; call signs and RIs in lower case or malformed; a
space where the RI's slash goes, and an RI with no plain name; `//` inside a
set and `/` inside a strip field; a strip or unbroken word over 69 when lines
are broken at 69;
characters the procedure can't carry (with a cleaned-up example); a 16L RI
message from a call sign or a P2P one from an RI; FLASH, and a precedence
other than the usual one; a chat with more than one line; unknown fields.
Anything shaped like a frequency is an error, and the issue never repeats it:
frequencies are controlled and are never sent in the clear, so channels are
named by designator.

## compose_send

Same request as `compose_check`. Refused with the issues while any error
stands. Otherwise the serials are taken (the station serial and the MSGID
serial are always the same number) and the message is queued:

`{"ok":true,"id":"AAR4XX-17","ids":["AAR4XX-17"],"to_targets":["AAR4XY"],"procedure":"16L_P2P_ABBR","message":"VZCZC\r\r\n...NNNN","issues":[...]}`

A collective queues one copy per station: `ids` and `to_targets` line up, and
`id` is the first. A station the core refuses is listed in `refused`.

Every message except chat carries the MSC digest and is signed with this
station's key; `"sign":"N"` sends it unsigned, and `signed` in the reply says
which. A message is signed only in a service whose address is the keypair's call
(Services, "One keypair, one call"). In any other service it goes unsigned,
`signed` is false, and the reply carries `unsigned_why`: "the S service's address
A is not this station's keypair C: sent unsigned". The same line is logged on
each copy. Codress (`ACP127_CODRESS`) takes `key`, one of the indicators
`compose_form` offers, and each copy is enciphered under it; `codress_key` in
the reply names the key used. `"hold":"Y"` queues it held, to go when it is
released (as the resend queue does for a net slot).

## compose_advise

`{"cmd":"compose_advise","template":"RRI","field":"ref_dtg","kind":"explain","question":"which DTG?", ...values}`

`kind` is `explain` (default) or `suggest`. `field` and `question` are
optional. → `{"ok":true,"source":"builtin","text":"..."}`

With no advisor, or when the advisor fails, the built-in guidance answers:
the field's hint, example and choices, and what is wrong with it now; or,
with no field, the template's summary and every error to fix, numbered.
`source` names the advisor when it answered; `advisor_error` says why it
didn't when it failed.

### Plugging in an advisor

`appliance-core --advisor PROG [--advisor-arg ARG ...]` runs PROG for each
`compose_advise`, with the request as its last argument:

```
{"kind":"explain","field":"ref_dtg","question":"which DTG?","template":"RRI","procedure":"",
 "template_title":"...","template_summary":"...","field_label":"...","field_hint":"...","field_example":"...",
 "values":[{"key":"ref_dtg","value":"2004Z"}, ...],
 "issues":[{"field":"ref_dtg","level":"error","text":"...","fix":"...","example":"022004Z"}, ...]}
```

It prints the answer as plain text or `{"text":"..."}`, within 10 seconds,
and exits 0. The core sends it nothing else, holds no key, and calls no
outside service; what the program does is up to it. In code, anything that
implements `compose::Advisor` can be set with `compose::set_advisor`.

## queue

`{"cmd":"queue","limit":100}` → `{"ok":true,"messages":[...]}`: outgoing
messages not yet sent, in the order they will go (the one on the air, then
FLASH, IMMEDIATE, PRIORITY, ROUTINE, oldest first within each). After them
come the messages whose burst is `written` to the outbox and waits for its
key, in the same order. Each message has the same fields as `list`, `state`
included; `limit` counts both.
With `--link-gate`, a message whose station has no link yet carries
`"waiting_for_link":true`; it goes as soon as one is reported, and the log says
"waiting for a link to B" and then "link to B is up". ACKs are never held.
A queued outgoing message (in `get`, `list` and `queue`) carries
`"held_for_gap_s":N` while the turnaround gap (`tx_gap`) holds its write: N whole
seconds the air must still stay clear. Every burst heard restarts the gap, so N
can grow again; the field is absent when nothing holds the write. A client that
sees it knows the message is waiting for the air, not stuck.

## log

`{"cmd":"log","after":0,"limit":100}` →
`{"ok":true,"events":[{"seq":41,"ts":1795269300,"id":"AAR4XX-17","text":"queued IMMEDIATE for AAR4XY"}, ...],"last":41}`

Oldest first. Pass the reply's `last` as `after` next time to get only new
lines.

No line quotes a capture's file name that carries its dial (the engine's
`_<dial>kHz` tag), nor the listing or payload files named after it. Each
becomes `a capture on DESIGNATOR` when a channel in the plan has that dial,
else `a capture`. Each line goes to standard output as the log holds it.

## list, get

`{"cmd":"list","limit":50}` and `{"cmd":"get","id":"AAR4XX-17"}` →
`{"ok":true,"messages":[{"id","direction","from","to","prec","precedence","state","attempts",
"created_at","updated_at","body","sends","last_error"?,"receipted","receipt","receipt_for","delivery_state"?}]}`

`sends` counts how many times a message went out whole on the air.

- `receipted` and `receipt`, on a message this station sent (`direction`
  `out`): whether its QSL receipt came back from the station it went to.
  `receipt` is `{"by","at","receipt_id"}`, or null while there is none.
  `by` is the station that sent the receipt, `at` is when it came (Unix
  seconds, UTC), and `receipt_id` is the id of the received receipt's own
  row. For example:
  `{"id":"STA-A-7","direction":"out","state":"sent",...,"receipted":true,"receipt":{"by":"STA-B","at":1795269300,"receipt_id":"CHAT-1A2B3C4D"}}`.
  `queue` rows carry the same fields.
- `delivery_state` on outbound messages is `next_hop_receipted` when that
  QSL came back and `unconfirmed` otherwise. Delivery is reserved for
  confirmation that the ultimate addressee received the message. The core has
  no event that records that confirmation.
- `receipt_for`, on a received message (`direction` `in`): the id of the
  message of ours a received receipt answers, "" for none.

### A receipt back: `receipted`

The receipt is Transport and the ACK is Data link, and neither changes the
other. `acked` stays the link's frame ACK. `receipted` is the QSL
from the station the transmission went to. ACP 127(G), November 1988,
para. 151.b (FLASH handling) says “Station to station receipts shall be
given.” Para. 206.b separately refers to when “delivery to an addressee of a
multiple address message has been accomplished.” A matching QSL establishes
receipt at that station, which may be a relay.

STANAG 5066 V1.0.2, Appendix A, p. 24, “Clarifications on selected
arguments of Primitives,” Service Type item 3, distinguishes
“Node-to-Node Delivery Confirmation” from “Client-to-Client Delivery
Confirmation.” Both refer to the HF subnetwork transfer. The core's 5066
ARQ log describes confirmation of the link transfer.

- **Where it is read.** Every ACP 201 receipt line received for this station
  is read the same way, however it came: as the body of a PNA1 frame, or as
  a bare chat line (a `CHAT-...` row). The BBS never takes a receipt for a
  machine command. The receipt's own row is stored as before.
- **The match.** The receipt line is `QSL _<prec>_<originator> #<serial>
  <time filed>/<receiving stations>`, as `qsl` builds it. It matches one
  message of ours (`direction` `out`) when all of these hold:
  - the receipt came from the station the message went to: its calling
    station (`-CM` taken off) is the message's `to`, and its receiving
    stations name it too;
  - its originator is the address the message went out under: the
    message's ACP 127 originator (after `DE`), its `from`, or this station's
    call;
  - its serial is the message's ACP 127 station serial, as a number ("0"
    when the message has none);
  - its time filed is the message's ACP 127 time filed, the 7 digits
    `DDDHHMM`, exactly.

  When more than one message matches, the newest one not yet receipted
  takes it.
- **Once.** The match is kept in the station's database (`out_receipts`),
  so it holds across a restart. The same receipt heard again matches
  nothing new. A second receipt for a message already receipted changes
  nothing and is logged. A receipt that matches no message of ours is
  logged as "a receipt for no message of ours" and changes nothing. The line
  then names, for each message of ours to that station, the condition it
  failed, for example `STA-A-7: serial 0011, not 9999`, or `no message of
  ours went to <station>`.
- **Resends stop.** The next-hop receipt stops automatic resends of that copy. Its log says "receipted by `<by>` at
  `<time>`: resends stopped". The ack timer passes it by (no "no ack ...,
  sending again"). It is not sent again when its station is heard, even
  while `unacked`. A resend already queued by the ack timer goes back to
  `sent`. Its `state` is otherwise left as the link left it: `acked`,
  `sent` or `unacked`. Nothing sends it again: the operator's `requeue` is
  refused ("receipted by `<by>` at `<time>`: next hop receipted"), and the BBS
  does not cancel it and call a routing rule's next address. `parts_resend`
  sends parts a station asked for as new messages, never an old message
  again, so it is unchanged.

### Following a message to `written`, `sent` or `failed`

The core pushes nothing: every reply answers a request, on the API port and
on the WebSocket alike. A burst is written on the core's own thread, a
moment after the send, so a screen polls for it:

- `get {id}` every second or so while its `state` is `queued` or `sending`.
  `written` means the burst is in the outbox and the y dialog
  (`key_prepare`) can open. Keep polling, more slowly, until `sent` (gale-key
  keyed it) or `failed` (`last_error` says why). `updated_at` changes with
  every state.
- Or poll `queue`: a message stays in it while `queued`, `sending` or
  `written`, each with its `state`, and leaves it once `sent` or `failed`.
- `log` with `after` carries the same steps as lines ("written to the outbox
  as ...", "keyed by gale-key", "not keyed by gale-key: ...") for the
  activity log; read the state from `get` or `queue`, not from the text.

`list` with `dir`, `get`'s in-box extras and `log` with `stream` are under
"In box" below.

## The station book: address book, nets, duty, log, monthly report

All of it works offline and lives in the station's own SQLite file. Lists in a
request are one string: `roster` is comma-separated, `members` semicolon-separated.
Times are UTC unix seconds.

### Address book

- `book_put` `{name, kind, call, ri, ale, members, note}`: add or replace one
  entry. `kind` is `station` (default) or `collective` (needs `members`). A
  station's `call` defaults to its name. `note` is 80 characters at most. The
  book has no field for a person's name, phone or address.
- `book_import` `{csv, source}`: CSV with a header row using the columns name,
  kind, call, ri, ale, members, note. Other columns are left out and listed in
  `dropped_columns`. Rows that don't check out are listed in `errors` with their
  line number. Returns `imported`, the number of rows taken.
- `book_export` returns `csv` in the same layout. `book_list` returns `entries`.
- `book_get {name}` finds an entry by its name, call, RI or ALE address.
- `book_remove {name}` deletes one entry.
- `book_resolve {to}`: `to` is one name or a comma list. It returns `stations`
  (collectives expanded, each station once), `unknown` (names the book doesn't
  have) and `loops` (collectives that contain themselves).

With the setting `book-auto-add-heard` on (ask 30; off by default), a
station the core hears (any frame from it) that the book doesn't know is
added as a `station`, its call its name, `source` `heard`, with the `service`
of the channel it was heard on. An entry already there is left as it is, and a
station heard where no service is known (no channel of the plan on its dial)
is never added.

`send` uses the book: a station name goes to its call, and a collective sends
one copy to each member, returned as `ids`. A name the book doesn't have goes as
written. `send` to `ALL` is a broadcast: every station takes it, none acks it,
and it is marked sent once it is on the air. No station may be called ALL.

Optional `payload_mode` selects a data mode from the destination service's
`payload_modes` table. Optional `transport` selects `arq` or `non-arq`.
`send` checks both before queuing any copies, using the same service and
controller requirements as Compose, and keeps both with every queued copy.
Absent or empty values leave the selection to the existing send path.

### Nets

Every success reply below includes `ok: true` and `store_mode`. Refusals
use the error envelope described under Local API.

| Request | Other success reply fields |
| --- | --- |
| `net_open {name, roster, exercise, ncs, note, channel}` | `id` (string, NET-n), `net` (one-element array of net summary rows) |
| `net_checkin {net, station, traffic, remark}` | None |
| `net_checkout {net, station}` | None |
| `net_status {net}` | `net` (one-element array of net detail rows) |
| `net_list {limit}` | `nets` (array of net summary rows, newest first) |
| `net_close {net}` | `net` (one-element array containing the closed net's detail row) |

A net summary row contains:

- Strings `id`, `name`, `ncs`, and `channel`. The last is the radio channel
  label in the channel plan, or an empty string.
- Booleans `exercise` and `open`.
- Numbers `opened_at`, `closed_at`, `sitting_end` (Unix seconds, with 0 for
  an unset end), and `checked_in` (the number of check-in records).
- `service` and its compatibility alias `world`, both strings when the
  channel has a service, otherwise both null.
- String arrays `roster` and `missing`. The latter lists roster stations
  that have not checked in.

A net detail row has all the summary fields, plus `note` (string) and
`checkins` (array). Each check-in contains strings `station`, `via` and
`remark`, numbers `at` and `out_at` (Unix seconds, with 0 for no checkout),
`traffic` (number of messages the station holds for the net), and
`in_roster` (boolean). The source `via` is `manual` for a hand check-in or
`radio` when heard.

When opening a net, `roster` can name collectives; they are expanded at
open. `ncs` defaults to this station. `channel` is optional. A scheduled
net takes its channel and sitting end from the schedule.

`net` can be left out while exactly one net is open. When the core hears any
frame from a station (a message, an ACK or traffic for someone else), the net
it was heard on checks that station in with `via: "radio"` (audit C):

- A net with a channel takes only stations heard on that channel: the one
  the radio was last set to with `tuner_channel`. With no channel known, no
  net with a channel takes anyone by radio.
- A net with no channel takes stations heard only while it is the one net
  open; with two or more open, it takes nobody by radio.
- A net opened from a schedule during its sitting takes nobody by radio
  after the sitting's end, though it stays open.
- A station of another service than the net's (its book entry's, else the
  channel it was heard on) is never checked in by radio (see Services). A
  net with no service takes a station of any service.

A station that checked out isn't put back in by radio. The operator can
still check anyone in by hand. `status` adds `net`, the open net's id.

### Net schedules

- `sched_put` `{name, days, time, minutes, roster, exercise, ncs, note,
  auto_open}`: add or replace a schedule. `time` is the start in UTC as HHMM.
  `minutes` is how long the net runs (default 60). `days` is DAILY, WEEKDAYS,
  WEEKENDS or a list like `TUE,THU`; put 1 to 5 or L in front of a day for that
  week of the month (`1SAT` the first Saturday, `LSUN` the last Sunday).
- `sched_list` returns `schedules`, each with its current sitting: `state` is
  `upcoming`, `due` (started and not opened) or `open`, with `start`, `end`
  and `net`.
- `sched_next {limit}` returns `sittings`: due and open ones first, then the
  next to start.
- `sched_open {name}` opens the net now with the schedule's roster, net control
  and exercise mark. Opened up to 30 minutes early, or during the sitting, it
  counts as that sitting.
- `sched_remove {name}` returns `{ok, rx_file}`.

What gale-rx needs (ask 28) is part of each schedule:

- `sched_put` also takes `plan`, `index` and `mode`. `plan` is the label of
  a scan plan in gale-rx's `net_plans` folder (`net03` for
  `net_plans/net03.plan`): 1 to 32 letters, digits, `-` or `_`, with a
  letter, never a frequency, its case kept. `index` is the plan's channel
  gale-rx holds, 0 to 999 counted from 0 in the plan's file order; with none,
  gale-rx takes the plan channel named by `channel`, else the plan's first.
  `mode` is `USB`, `LSB`, `CW` or `AM`, given only with an `index` (gale-rx
  sets a mode only with one; blank is USB). An `index` needs a `plan`. Each
  left out keeps what the schedule had; sent empty, it is cleared.
- `sched_list`, `sched_next` and `sched_put`'s reply show `plan`, `index`
  (a number, or `null` for none) and `mode` on each schedule.
- `sched_put` and `sched_remove` answer `rx_file`: `written`, `off` (no
  `rx-schedule-dir` set: no file is written) or `not written: WHY`.

With `rx-schedule-dir DIR` set (a host setting in appliance.conf; none by
default), the core writes `DIR/net_schedule.txt` and `DIR/slot-channels.txt`
on every `sched_put` and `sched_remove`, at start, and whenever its half-minute
look at the schedules finds them changed (an import, a bundle, a restore, or
a week-of-month day coming into the week). The format is in docs/formats.md,
"The gale-rx schedule file". A failed write is logged once.

The core looks at the schedules every 30 seconds. It logs, once each, a net
that starts in 15 minutes and one that is due and not open. A schedule with
`auto_open` opens itself at the start time. The operator opens the others.

### Net call-up

`net_callup` `{net, who, text, prec, unclas, channel, service}`: one
ACP 126 SIMPLE message from this station to `ALL`, the broadcast address. Every
station that hears it takes it and none acks it, and the sender marks it sent
once it is on the air. `who` is `missing` (default: roster stations not yet
checked in) or `all`. The called stations go on the call line when they fit
in 69 characters, else the call line is NET. The text is the appliance's own
wording:

    NET TUESDAY NET IS OPEN. NET CONTROL IS NCS-A.
    NOT YET CHECKED IN: STA-C STA-D
    CHECK IN WITH NET CONTROL.

An exercise net puts EXERCISE EXERCISE EXERCISE first and last. `text` adds a
line. No UNCLAS line unless `unclas` is true, as in the samples' net roster.
`service` names the sending service. Its own address goes in the heading
after DE. The optional `channel` is the three-letter heading designator
after VZCZC. It is not the radio channel. Omit it or leave it empty to use
the service table's `messages.channel_designator`. If the table assigns
none, the heading uses bare VZCZC. The queued call-up carries the net's radio
channel when the net has one. A service that crosses that channel's service
is refused. For a controller send, the radio channel must match at prepare,
confirmation and submission. The controller still selects the channel and
refuses a mismatch. With no net radio channel there is no match requirement.

The success reply contains `ok: true`, `store_mode`, `id` (the outgoing
message ID), `net` (the net ID), `to_station` (the string `ALL`), `called`
(an array of station strings), and `message` (the generated message
text). The core logs the call-up.

For controller reception, radio check-in waits for the controller's report
matching the received burst. Its receive channel and service determine
which open net can record the check-in.

### Duty and the station log

- `duty_on {operator, note}` and `duty_off {turnover}`. One operator is on duty
  at a time.
- `duty_status` returns `on_duty`, `operator` and `since`, plus
  `last_turnover`, the last note left for the next operator. `status` adds
  `on_duty`.
- `log_add {kind, text}`: `kind` is `note`, `comspot` or `beadwindow`. An entry
  made during an exercise net is tagged as exercise.
- `station_log` `{from, to, limit}` returns `entries`, oldest first. The core
  adds its own entries for nets opening and closing, check-ins and check-outs,
  duty on and off, and turnovers. Nothing is ever pruned.

### Monthly report

`report_monthly {month: "2026-11"}` (default: this month, UTC) returns:

- `duty_tenths`: duty hours times ten.
- `nets`, `nets_exercise`, `nets_as_ncs` and `checkins`.
- `sent`, `sent_acked`, `sent_failed`, `received` and `exercise_messages`.
- `comspots` and `beadwindows`.
- `text`: the same report as plain upper-case lines of 69 characters or fewer,
  ready to send as a message body.

A message counts as an exercise when one of its lines starts with EXERCISE. The
report's layout is the appliance's own; MARS's monthly report form wasn't
available to copy.

## Station files: rosters, address books, frequency cards, net schedules

- `mars_import {data | text, kind, source, service}`: reads a member roster, address
  book, frequency card or net schedule. `data` is the file in base64 (a
  `.xlsx` or text), or `text` is a text table. `kind` is `auto` (the default),
  `roster`, `book`, `freq` or `schedule`. Returns `imported` and `sheets`,
  each with `sheet`, `kind`, `header_row`, `rows`, `imported`, `names`,
  `left_out`, `problems` and, for schedules, `frequencies_withheld`. What each
  file should look like is in docs/formats.md. Personal details are never
  imported. A frequency card gives each channel's designator and use only:
  its frequencies and modes are never read or stored (they are the station
  controller's), and each sheet counts them in `frequencies_withheld`. A
  schedule's frequency column is withheld the same way, and the schedule's
  channel is left empty. `service`
  is required: what the files hold takes it (`service: name the service
  these files are of`).
- `channels_list`: the channel plan as `channels`, each with `name` (the
  designator), `label` (its everyday label, such as an HFLink label, or
  ""), `service` (see Services), `world` (the same value, for one release),
  `use`, `source`, `ant_rx` and `ant_tx`, and, beside them, the station
  controller's channel table of record (below). The plan holds no frequency
  and no mode: those are the station controller's.

### The channel table of record (Network management; stage 3)

The station controller (greybeard-ale docs/station-controller.md, "The view and
the reload") holds the channel table of record: each channel's label, service,
mode and dial. The core keeps labels only. It reads the table by label, service
and mode from the controller's reply on its controller socket
(`controller-socket`), and stores nothing of that reply. No reply of the core
carries a dial: a `dial_hz` the controller sends is dropped unread. The core
passes a row's `mode` on for the screen only, and decides nothing by it.

- `channels_list` asks the controller `{"cmd":"channels"}` on each call (about
  1 s), and adds:
  - to each plan row: `mode`, the table's mode for the row whose upper-cased
    label is the designator, in the plan row's service, else null;
    `in_record`, true when there is such a row; and `held`: true.
  - after the plan rows, each row of the table the plan does not hold in its
    service: `{name, label:"", service, world, use, source:"table of record",
    ant_rx, ant_tx, mode, in_record:true, held:false, loadable}`. `name` is the
    upper-cased label when that is a designator, else the label as given. `use`
    is the row's (""), the ports the row's (1). `loadable` is true when a
    `channels_reload` would put it in the plan.
  - `record`, the table's state:
    - `{state:"table of record", loaded_at, from, count, refused:[{file, why}]}`:
      `loaded_at` and `from` (`start` or `reload`) say when the table in force
      was read, and `refused` lists the files the controller refused then.
    - `{state:"none", why}`: the controller has no table of record (its stage 1
      fallback is not listed), or this station has no controller set up
      (`controller-socket`); `why` says which.
    - `{state:"not answering", why}`: the controller did not answer in time, or
      answered `channels` with a refusal (an older controller has no
      `channels`); `why` gives its reason.
    With no table read, no row is added and each plan row has `mode` null and
    `in_record` false.
- `channels_reload {}` (an operator change) orders the controller
  `{"cmd":"channels_reload"}` and waits up to about 10 s. The controller reads
  its table again as the station user; it refuses the whole reload while a
  claim is held or a send waits, or when a file is refused. A refusal is
  `ok:false`, error "the station controller: REASON", with `refused` when the
  controller lists files. No answer is `ok:false`, "the station controller isn't
  answering: nothing reloaded". With no controller set up: "no station
  controller is set up for this station (controller-socket): nothing
  reloaded". On the controller's ok, the core's plan follows the new table, row
  by row:
  - The designator is the upper-cased label. A row whose label is not a
    designator goes in `not_loadable`, by its label. So does a row whose service
    has no table here, and each row whose designator the table holds twice
    (in two services, or as two labels that differ only in case): the plan
    holds a designator once. `channels_list` gives such a row `loadable` false.
  - Otherwise the row's label entry is put: its service from the row (a channel
    the plan held in another service is moved, and listed in `moved` as `{name,
    from, to}`); its label kept when the plan's channel has one, else the
    designator when it fits the everyday-label rule (above), else none; `use`,
    `ant_rx` and `ant_tx` from the row when it has them (a use shaped like a
    frequency is dropped; a port other than 1 or 2 is not taken), else kept (a
    new channel: "", 1 and 1); `source` "table of record".
  - A plan row with `source` "table of record" that the new table does not hold
    in its service is kept, and listed in `not_in_record`.
  - The reply: `{ok, added, replaced, same, moved, not_loadable, not_in_record,
    names_file}`. `names_file` is the controller's report of the naming file it
    wrote (`written_at`, `rows`, `left_out`), or null, with `names_why`. The
    reply has no frequency and no mode. The controller's own `changed` and `scan`
    are not passed on: `channels_list` shows the table now in force.
  - A late answer (after the 10 s) may still have reloaded the controller's
    table: `channels_list`'s `record.loaded_at` and `from` show it, and a second
    `channels_reload` brings the plan to it.
- A row of the table of record keeps the table's service and stays in the plan.
  The core asks the controller (about 1 s) when a change would need it:
  - `channel_put` that changes the service of a channel the table holds in its
    plan service is refused: "channel X is a channel of the table of record, in
    service S: the table gives its service". Its label, use and ports change as
    for any channel, and the entry's `source` becomes "entered by hand".
  - `channel_remove` of a channel the table holds in its plan service is
    refused: "channel X is a channel of the table of record: it leaves with the
    table".
  - When the controller does not answer, or has no table of record, neither is
    refused: the core cannot tell, and the next reload puts a table row back.
- In training, `channels_reload` is refused, `ok:false`, error "training: the
  station's channels are not reloaded in practice", and nothing is sent to the
  controller. `channels_list` reads the real station's controller (read only)
  beside the practice plan, and `channel_put` and `channel_remove` are checked
  against the real station's table the same way (see Training).

### The channel plan's other calls

- `channels_get_full {}`: retires. For one release it answers as
  `channels_list` does, with `note`: "frequencies and modes are the station
  controller's channel table". It carries no frequency.
- `channel_put {name, label?, service?, use?, ant_rx?, ant_tx?}`: enters or
  changes one channel's label entry by hand. `service` is a service with a
  table (`world` is read for one release); left out, it keeps the
  channel's, and a new channel needs one. `label` is the channel's everyday
  label: 1 to 16 letters, digits or `- / . _`, with a letter, never a
  frequency, kept in capitals; left out it is kept, sent empty it is
  cleared. `use` is what it is for, never a frequency. `ant_rx` and `ant_tx`
  are the tuner ports the channel receives and transmits on: `1` or `2`,
  blank meaning 1; anything else is refused; left out, each keeps the
  channel's port, and a new channel is 1 and 1. Returns `name`, `result`
  (`added`, `replaced` or `same`), `label`, `service`, `world` (for one
  release), `use`, `ant_rx` and `ant_tx`.
  - **For one release** a `frequency`, `unit` or `mode` sent by an older
    client is ignored: nothing of it is read or stored, the call goes on
    with the other fields, and the reply adds `ignored` (the names of the
    fields left out) and `note`: "frequency and mode are the station
    controller's: not stored". After that release they are refused.
  - The CHANNEL form has no frequency, unit or mode field.
- `channel_remove {name}`: takes a channel out of the plan.
- `sched_put` also takes `channel`, a designator, and `sched_list` returns it.
  A frequency there is refused. `sched_list` gives each schedule's
  `service`, its channel's (null with none), and the schedule's nets take it.

## Tuner: the LDG AT-200PC through the core

The tuner's driver is greybeard-ale's daemon (`ldg-tuner/1`, its
docs/ldg-tuner.md section 5). The core forwards these calls to its socket,
set with `--tuner-socket PATH` or `tuner-socket` in the settings file, and
passes the reply through: `ok`, `result` as the daemon gave it, and on a
refusal `code` and `error` as the daemon gave them (`refused-antenna`,
`refused-power`, `refused-no-channel`, `refused-keyed`, `tuner-absent`,
`busy`, `timeout`, ...). `tuner` is the daemon's whole status block,
unchanged: `contract_rev`, `channel {ant_rx, ant_tx, recalled_on}`,
`relays.antenna` and the rest. With no socket set, `tuner_status` answers ok
with `tuner` null, `fitted` false and `why` "no tuner is set up on this box
(tuner-socket)" (no tuner fitted: the station as built, not a fault; `note`
keeps the same words for one release), `tuner_channel` records the channel
(below), and the others answer `no-tuner`.

A channel is named by its designator. A frequency never comes in or goes out
on this port: the core looks it up and sends it only to the local socket. A
request holding `freq_hz` is refused.

- `tuner_status`: the status block.
- `tuner_channel {channel}`: a channel change. Sends the daemon
  `tuner_channel {freq_hz, ant_rx, ant_tx}` from the channel plan's frequency column (the
  departure under Services, "Channels belong to the link controller"); it
  switches to `ant_rx` with RF off and recalls the memory for `ant_tx`.
  Returns `channel`, `steps`, `result` and `tuner`. A channel outside 1.8 to
  54 MHz, or one with no frequency held (a channel added by label alone), is
  refused (`refused-range`) without asking the daemon. The core
  records the channel whether or not a daemon is set up. With
  no daemon set up or answering, ok: there is nothing to tell it.
- `tuner_recall {channel}`: recalls that channel's memory, by the same column.
- `tuner_bypass`, `tuner_store`, `tuner_pre_tx`, `tuner_post_tx`: as the
  daemon's calls.
- `tuner_antenna {port}`: `1` or `2`.
- `tuner_set {L, C, hilo}`: L and C 0 to 127, hilo `hi` or `lo`.
- `tuner_tune {kind, confirm, watts?, store?}`: refused while transmit is
  pinned to gale-tx/WAV (`refused-tx-locked`), as it is today, because a
  tune is a transmit. Unpinned, it is refused under EMCON, without the
  operator's `confirm` of `Y`, or above 25 W (`refused-power`; `watts`
  defaults to 10). Then: `tuner_pre_tx`, a carrier of `watts` keyed by CAT or
  PTT, `tuner_tune`, `tuner_store` (unless `store` is `N`), carrier off,
  `tuner_post_tx`.

The core keys nothing itself: gale-key does (see "Keying: the core asks
gale-key"). Around every `key` the core sends gale-key, the operator's and the
standing ones alike, it runs the daemon's sequence:

1. `tuner_pre_tx`, with RF off: the tuner switches to the channel's `ant_tx`.
2. `key` to gale-key, only when `tuner_pre_tx` answered ok. When it refused,
   gale-key isn't asked, the burst stays `written`, and the reason
   (`tuner_pre_tx CODE: why`) is shown: in `key_confirm`'s error for the
   operator's y, and in the message's log for a standing key, which is tried
   again 30 s later.
3. After gale-key's reply, keyed or not, `tuner_post_tx` (back to `ant_rx`),
   retried on `refused-keyed` with a bounded backoff, each try in the log.
   gale-key answers a key when it has ended. When its reply came after
   `--gale-key-timeout-ms` (it was still keying), the core first waits until
   gale-key's `status` says it is no longer keyed (at most 130 s, gale-key's
   120 s key cap and a margin). When `tuner_post_tx` is never taken, the
   message's log says the tuner didn't go back to the RX antenna.

With no tuner daemon set up, or none answering on its socket, gale-key is
asked exactly as without one. Keying is by CAT or a hardware PTT line only:
a keyer that keys any other way, VOX above all, is refused.

## Modem decodes: unverified, whole

Every burst greybeard-ale's 110A or 110D modem decodes (each payload file its
`CAPTURE.modems.json` lists, its size and sha256 checked) goes into the inbox
as it came, before the core reads it (issue 3 ruling: flagged UNVERIFIED, no
bytes hidden):

- id `DEC-` and the first 12 hex digits of the burst's sha256; `direction`
  `in`; `core_state` `unverified`, and `"unverified": true` on each `list`,
  `get` and `search` row; from and to `UNKNOWN`; precedence R.
- The body is every byte: printable ASCII and line feeds as they are, a
  backslash as `\\`, tab as `\t`, carriage return as `\r`, any other byte as
  `\xNN`, so the bytes can be had back exactly.
- Nothing about it is checked by the core and nothing is acked. The log line
  names the waveform, the byte count, the payload file and the sha256.
- The core still reads the same bytes as usual, so a message, ack or chat it
  finds in them is its own row too, with its own state.
- The same bytes heard again (another capture of the same burst) aren't stored
  twice.
- `status` counts them as `unverified`. They aren't in `pending` (not a
  message to act on) or its errors.

### Where decodes are read: the scanner's capture folders

The core reads decodes from the scanner's own capture folders, taken from the
same folder list `captures_list` reads (Data link): `--captures` and
`--captures-fallback`, then each service's `data.captures` and the
`captures/` in its `data.fallback`. No flag beyond those is needed.

The listings in a radio recordings folder's `captures/` are not read for
decodes, wherever the folder comes from: `radio-recordings`, a folder under
`terminal-dir`, or the radio table's `recordings_dir`. The recorder is not in
the receive path: live receive comes over SIS (Keying, "Received traffic
comes up as S_UNIDATA_INDICATION"). `captures_list` still lists those
recordings, for nets and for debugging.

- A listing in `--captures` or its fallback is known by its file name, so one
  moved from the fallback into the store is read once. A listing in a
  service's folder is known by its folder pair and its name: a service's
  fallback and its `data.captures` are one pair, so a listing moved between
  them is read once, and two services' listings with the same name are both
  read. Names already in `DB-DIR/NAME-captures-seen.txt` from an older core
  still count as handled.
- A burst read twice (in two folders, or over SIS and in a folder) makes one
  row: the same bytes make the same `DEC-` id, and the same plain traffic the
  same `PLAIN-` id.
- Old traffic is not fed in. On a first start (no `NAME-captures-seen.txt`)
  every listing already in any folder counts as handled. On a later start, a
  folder the core has not read before is taken in when it is first there: its
  listings written before that start count as handled, and later ones are
  read.
- A listing with no sidecar beside it gives its own `service` and `label`.

## The radio side: scanner, calls heard, health, recordings (gale-web)

greybeard-ale's scanner, decoder and clock write files and answer on the
scanner's control socket; the core reads them and passes them on, so gale-web
needs only port 4100 (issue 3). The core does no ALE or modem work here.

**Channels go by name, never by frequency.** The core's own plan holds no
frequency (see Services), so a dial read from a scanner's file is named from
what that file or the scanner gives with it: its `label` when it carries one,
else its label in the scan plan
(`record`/`voice HZ:LABEL`), else its place in the scan plan, `W<window>C<channel>`
(1-based), else, in a scanner's reply, its place in the running window the
reply names, else `unlisted`. No reply carries a key with `khz`, `hz` or `freq`
in it.

**Where the files are.** Settings (config keys, or the same as `--options`),
each defaulting to `GALE-DIR/<usual name>`: `gale-dir` (default `.`; the
terminal image runs the core in `/var/lib/gale/local`), `words` (a prefix: the
file itself, else the newest `PREFIX-YYYYMMDD.jsonl`, else `PREFIX.jsonl`),
`scan-log`, `wwv-dir`, `gps-status` (`gps/status.json`), `health-file`,
`engine-status`, `lqa-db` (read only), `favourites`, `own-address`,
`scan-plan` (`plans/scan.plan`), `radio-file`, `terminal-dir` (the station's
directory on the store, `<terminal>/` in a service table's folders; default
GALE-DIR), each service's `SERVICE-words` and `SERVICE-own-address` (see
Services), `modem-rx` (`modem-rx`, the
receive event log's folder); recordings come from `captures` (else
`GALE-DIR/captures`). `modem-rx-fallback` (no default: not read) is where the
event log's writer goes while the store fails. On Gangleri they point under
`/srv/greybeard-store/greybeard-ale/gangleri/`. `radio-table` is the station
controller's radio table (default `/etc/greybeard-ale/radios.json`, the
controller's own; greybeard-ale `docs/station-controller.md`, "The radio
table"), read only, for what the controller's `status` does not carry: whether
a radio receives (`receive`) and which program keys it (`ptt`). An empty
`radio-table` reads none.

**A store that isn't there.** A missing file or folder never fails a call: the
part that needed it says `"available": false` with `why`. With `store-root`
set, every reply below carries `"store": {"root", "mounted", "why"?}`;
`mounted` false means the drive isn't mounted on it, so what the reply shows
is not the store. With no `store-root` set, the replies carry no `store`
block and carry `store_why` instead: "no store-root is set: the core does not
check that a data store is mounted". A `store` block always means a store is
set.

### scanner_status

`{"cmd":"scanner_status"}` returns `{ok, source, reachable, polled_at,
last_ok_at, error?, view, scanner, scanner_stale?, incoming?, store?}`.

- `view`: `incoming` (a call to our own address in its service, heard in
  the last 60 s; then `incoming {caller, channel, service, world, end}`,
  `world` the same value for one release). It is looked for in the newest
  word log of every service with a table and the station's `words` log, each
  file once, as `word_feed` with no service reads them. The same transmission
  reported by two logs, or twice by one, is one: a word repeated (the same
  time to the millisecond, channel, type and characters) counts once, from the
  service's log before the station's; and two transmissions on one channel
  from one caller, no more than the word gap (1.2 s) apart, are one
  transmission, spanning both, its called addresses both's, its service the
  first log's that names one. So a call heard in a service's log is judged
  once, against that service's own addresses, never again through the
  station log's copy. Then `scanning`, `hold`, `recording`, `wwv`,
  `starting`, `stopping`, or `no scanner` (no `link-socket`, or it isn't
  answering).
- `scanner`: the scanner's whole status reply (greybeard-ale
  `src/control_socket.h`), polled every `link-poll-ms`, with its channels
  named: `state`, `plan`, `windows`, `window`, `channels`,
  `channel_labels`, `channel_count`, `visit`, `visit_s`, `visits`,
  `stream_unix`, `hold` (`{window, left_s, record_channel?, record_label}`
  or null), `order_pending`,
  `plan_pending`, `engine`, `visit_remote`, `clock` (`wwv`|`host`),
  `clock_counter`, `wwv_blocks`, `last_wwv_unix`, `plan_switches`, `note`.
  The window's channels come out the same from either scanner: `channels`
  is their names in window order (a label, or `W<window>C<n>` for a channel
  with none), `channel_labels` the labels (null for none) and
  `channel_count` how many. A newer scanner (greybeard-ale
  docs/amateur-world.md) sends `channel_labels` and a count; an older one
  sent `channels_khz`, which is named here and dropped (a dial named nowhere
  is `W<window>C<n>` by its place in the reply's `window`, as above). That older form is
  read for one more release only. The scanner's service fields pass
  through as they are: `channel_services` (each window channel's service,
  null for none), `services`, `service_channels` and `service_auto_channels`
  (per service, `{"<service>": N}`: how many channels of it the scan holds,
  and how many of those allow automatic control; they replace the retired
  `amateur_channels` and `amateur_auto_channels`), `cycle_s`, `cycle_long`, `trim_available`,
  `trim_channels`, and with an identity file `own`, `listen_only`,
  `own_error`. From a scanner that still sends the retired world fields,
  `channel_worlds` is passed as `channel_services` (for one release), and
  `world` (`mars`, `amateur` or `both`) is dropped: the services worked are
  in `services_list`.
  Fields the scanner adds later pass through, named the same way. Null
  before the first good reply; when the scanner stops answering, the last
  one stays with `scanner_stale: true`.

### The scanner through the station controller

The scanner is the RSP2's driver under the station controller (greybeard-ale
`docs/station-controller.md`, "The scanner: the RSP2's driver"). With `link =
controller` the core asks the controller, never the scanner, on its local socket
(`controller-socket`): `scan_status` in place of the poll of the scanner's
`status` (the link state, `gate`, `clock` and `stations`, comes from its
receiver's `scanner`), and `scan_hold`, `scan_release`, `scan_record`, `scan_trim`
and `scan_identity` in place of the orders below. The calls the kiosk makes, and
their replies, do not change. `link-socket` is then not read, and the start says
so. `--scan-via scanner` keeps the scanner's own socket until the controller
carries the scan (the cut-over); it is host plumbing, locked.

- `scanner_hold {window}` goes as `scan_hold` with the plan the receiver runs
  now, so a hold aimed at a window of a plan since changed is refused by the
  controller ("plan NAME is not scanned now").
- `scanner_record {channel, service?, seconds}` goes as `scan_record` by the
  channel's label and service (the channel plan's, else `service`); a place
  `W<w>C<c>` is not taken through the controller.
- `scanner_trim {on, service?}` goes as `scan_trim` for `service`, else the one
  service worked whose table has a trim rule (`service: name the service to
  trim` when there are none or several).
- `identity_set` asks `scan_identity {service}` in place of `reload-identity`.
- The services worked go down as `services_on {on}`, the whole list, at the
  core's start and on every change; when a poll shows the controller holds
  another list, the core sends it again (at most every 30 s). A refusal (the
  controller refuses a list with no service scanned) is said in the
  `settings_set` reply's `controller`.
- A refusal from the controller comes back as the call's `error`, the
  controller's `reason` as it gave it.

### scanner_hold, scanner_release, scanner_record, scanner_plan

Orders to the scanner, forwarded to its control socket as the tuner calls are
to the tuner daemon (or through the station controller, above). (`hold` and `release` are the message calls; these have
their own names.) Each returns the scanner's own reply, named the same way:
`{ok:true, order, window?, seconds?}` or `{ok:false, error}`. The scanner
takes an order between visits: `scanner_status` shows `order_pending` until
it has. None of them transmits.

- `scanner_hold {window, seconds?}`: stay on plan window `window` (1-based),
  for `seconds` (above 0, at most 900; default 600).
- `scanner_release {}`: scan again.
- `scanner_record {channel, seconds}`: hold that channel's window and record
  it (seconds above 0, at most 900). `channel` is a name as above: a
  designator or `W<w>C<c>` is looked up and sent to the local socket only;
  any other name goes as the scanner's own label.
- `scanner_plan` retires: it is refused, "the scan plan comes from the
  service tables". The scan set is the tables' and the services worked.

Refused by the core, before anything is sent: a bad window or seconds, an
empty or malformed channel name, no scanner to ask.

### scanner_trim

`{"cmd":"scanner_trim","on":"Y"}` (or `"N"`; `true`/`false` too) turns the
scanner's 15 s trim on or off. The trim and the rule for it are the
scanner's, offered per service by the table's `receive.trim` (`services_list`
shows it): with it on the scanner visits only the channels of a service with a
trim rule that the rule keeps (`auto_only`: those where automatic control is
allowed), never drops a channel of a service with no trim rule or a net slot,
and keeps the setting across its restarts. The core holds no part of it. It forwards `trim on` or `trim off`
to the scanner's control socket, as it does the orders above, and returns
the scanner's reply, named the same way: `{ok:true, trim_active, windows,
channels}` (`channels` a count), or `{ok:false, error}` as the scanner gives
it (with no service worked that has a trim rule the scanner refuses it).
`scanner_status` shows `trim_available`, `trim_channels` and `trim_active`
from the scanner's own status. Nothing transmits.

Refused by the core, before anything is sent: `on` missing or not Y/N, no
`link-socket`.

Where it goes later: under the roadmap's layers (greybeard-ale #18) the
scanner becomes the RSP2's driver under the station controller and takes its
orders, the trim among them, from the controller. When that lands this call
goes to the controller instead of the scanner's socket; its fields stay.

### audio_status, audio_set

The sound card that carries each radio's audio, and its levels (greybeard-ale
issues #122 and #123; greybeard-ale `docs/audio-setup.md`). Both go to the
station controller's local socket (`controller-socket`) and the core returns the
controller's reply. The core reads no card and holds no level: the controller
reads the live system (the radio table, `/proc/asound`, the mixer; on a radio
head the head's own card over its ssh) and keeps the levels it sets, setting them
again when it starts.

`{"cmd":"audio_status"}` answers `{ok:true, radios:[AudioRadio]}`, one row per
radio of the table, in `core-api.json`'s `AudioRadio`: `kind` (`card`, `head`,
`none`), `where`, `card`, `source`, `stream`, `ok`, `why`, `differs`, and
`capture` (the receive level into the modems) and `playback` (the transmit
drive into the radio), each `{control, percent, muted, balanced, controls,
held}` or `null`. A radio with no sound card (the RSP2) is a row with `kind`
`none` and the reason. No frequency, call or path is in the reply.

`{"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":20}`
(`control` optional, a name from `controls`) sets one control and answers what
the card reads back: `{ok:true, radio, direction, control, percent, card}`, or
`{ok:false, error}` as the controller gives it: the radio is keyed, the card has
no such control, the card did not take the level. The controller refuses a set
while the radio is keyed, and takes it from the core's unit only.

Refused by the core, before anything is sent: a missing or unplain `radio`, a
`direction` other than `capture` or `playback`, a `percent` that is not a whole
number from 0 to 100, no `controller-socket`. Training refuses `audio_set`: the
card is the real station's.

### settings_list, settings_set, settings_reset, keying_settings

The station's settings as the operator sees them (src/settings.h). Every
setting is one row of a table compiled into the core. Alex's ruling
(2026-11-26): only host plumbing is kept from the operator. Store paths,
ports, programs and link plumbing are `locked` and stay in appliance.conf;
the operator edits every other setting, the station call included.

- `settings_list {group?, all?}` returns `{ok, settings[], file, records[]}`.
  `records` is each kind of record and its class (ask 26, below). Each row:
  `{key, group, label, type, class, gate, applies, choices?, min?, max?,
  unit?, value, default, source, pending_restart, help?, warning?}`, or for
  an `action` row (`service-calls`, `cipher`) `call` in place of the value:
  the call that sets it. `type` is `text`, `int`, `bool` (`yes`/`no`),
  `choice`, `call`, `list` or `action`. `source` is `operator`, `command
  line`, `config` or `default`. `applies` is `now` or
  `restart`; `pending_restart` is true when the saved value differs from the
  one in force since start. `group` filters (Station, Services, Keying,
  Display, Traffic, Book); locked rows show only with `all:"Y"`.
- `settings_set {key, value, confirm?}`: `key` takes `-` or `_`
  (`ptt_line`). A row with `gate:"confirm"` (station, and
  cat-ptt when turned on) answers `{ok:false, confirm_needed:true, warning}`
  until it is sent again with `confirm:"Y"`. Reply: `{ok, key, value,
  changed, applies, restart_needed, also_set[]?, keys_made?, fingerprint?,
  note?}`. A new station call has its keys made at once (`fingerprint`) and
  starts its own message store at the next start.
- **Turning a service off and on** is `settings_set {key:"services", value}`: `value` is the
  names of the services to work, separated by spaces or commas (`"amateur mars"`); an empty
  string works none. It applies now, with no confirm gate: it keys nothing. Each name must have
  a table with `worked` true; any other is refused, naming it (`services: the S service's table
  is not worked on this station: it cannot be turned on`, or `no table for service `S``), and
  nothing changes. The reply adds `services[]` (worked now), `turned_on[]`, `turned_off[]` and
  `controller` (`told`, or why the station controller was not told; the setting stands
  either way, and the core tells it again at its next start). `settings_reset {key:"services"}`
  works every service whose table has `worked` true, which is also the default. The row's
  `choices` are the services whose table has `worked` true; `value` is the list in force.
  `services_list` shows the result. For one release `settings_set {key:"world"}` is read as
  `services`: a service name works that one alone, and `both` works every service the row
  allows.
- `settings_reset {key}`: drops the operator's value; the config's or the
  default stands again.
- `keying_settings {}` returns `{ok, keying, file}`, `keying` being the
  object in the keying file.

The operator's values are kept in DB_DIR/operator-settings (`key = "value"`,
mode 600), written whole by the core, never by hand. The core never writes
appliance.conf. At start they are read after appliance.conf and the command
line, so the operator's word stands; a line no longer valid is skipped with
a log line and never stops the core.

The new rows (asks 35, 36):

| key | values | applies |
|---|---|---|
| `services` (group Services) | the services worked, from those whose table has `worked` true (default: all of them) | now |
| `world` | retires: the station has a list of services worked (`services`); read as `services` for one release, and never shown | now |
| `tx-world` | retires: a send carries its own service (see Services) | now |
| `ptt-line` | `RTS` or `DTR`; must match switch S1001 in the SCU-17; unset until chosen | now |
| `cat-ptt` | retires: PTT is the hardware line only, and gale-key refuses to start with it on (greybeard-ale `docs/station-controller.md`) | now |
| `engineering-readouts` | `yes`/`no`, default `no` | now |
| `screen-profile` (group Display) | choice `<profile>:<lang>`: `new:en` (default), `classic:en`, `new:ste` (Simplified Technical English; the new profile only); selects the screen profile and the language together; a language is added by one entry in the row's choice list in `settings.cpp` | now |
| `book-auto-add-heard` (group Book, ask 30) | `yes`/`no`, default `no`: stations heard are added to the book, in the service of the channel they were heard on | now |

Two host rows are new as well, locked like the other host plumbing:
`rx-schedule-dir` (where gale-rx's schedule files are written, ask 28) and
`lock` (the kinds of record the host locked, ask 26). A third,
`radio-recordings`, names the radios' recordings folders (`captures_list`).

**The keying file** (`keying-file`, default GALE-DIR/keying.json, mode 644)
is for gale-key, greybeard-ale's host keying service. The core writes it
whole (temp file renamed over it) at start and on every change of a keying
row:

```
{"version":1,"ptt_line":"RTS"|null,"cat_ptt":false,
 "engineering_readouts":false,"screen_profile":"new:en","station":"CALL",
 "updated_at":UNIX}
```

It no longer carries `world`, and `keying_settings` shows none. The core no longer
writes GALE-DIR/world either: the scanner learns the services worked from the station
controller.

**Which service the station rows belong to.** None. `station` (the call in `status` and the
settings row) is the message center's own call. It is the source of every message of a service
whose table names no identity file; a service whose table names one sends from its own address
(Services, "Each service's address on a send").
`own-address` is the station's own ALE address, and it is the calls of a service whose table
names no identity file. A service whose table names one has its own calls, in that file
(`identity_get`, below), and its station ID is sent from them.

The core never keys the radio. There is no VOX setting, and none will be
added.

### Record classes (ask 26)

The station's records come in kinds, each with a class: `operator` (the
default: the kiosk changes it) or `locked` (the core refuses every call that
would change it). Only the host locks a kind, with a `lock = KIND` line in
appliance.conf (repeatable, or `--lock KIND`); the kiosk can't. An unknown
kind stops the core at start, with the list of kinds.

| kind | label | calls refused while it is locked |
|---|---|---|
| `channels` | Channel plan | `channel_put`, `channel_remove`, `channels_reload`, `mars_import`, `bundle_load`, `station_restore` |
| `schedule` | Net schedule | `sched_put`, `sched_remove`, `mars_import`, `bundle_load`, `station_restore` |
| `book` | Station book | `book_put`, `book_remove`, `book_import`, `mars_import`, `bundle_load`, `station_restore` |
| `key-tape` | Key tape | `key_import`, `key_open`, `key_zeroize`, `net_tape`, `station_restore` |
| `cipher` | Cipher module | `cipher_install`, `cipher_remove`, `handout_import`, `station_restore` |
| `cards` | Cards and keymasters | `card_import`, `card_check`, `card_keymaster`, `keymaster_accept`, `keymaster_refuse`, `station_restore` |
| `handouts` | Member handouts | `handout_import`, `station_restore` |
| `forms` | Form templates | `form_template_put`, `form_template_reset`, `station_restore` |
| `guide` | Guide pages | `guide_page_put`, `guide_page_reset`, `station_restore` |
| `bbs-rules` | BBS guard list, aliases and routes | `guard_set`, `alias_set`, `alias_del`, `route_set`, `route_del`, `route_move`, `station_restore` |

The check is made once, before any handler runs, so it covers `form_submit`
too: a form's action comes back through the same door. A refusal is
`{ok:false, error:"locked: Channel plan (channels) is locked in
appliance.conf on this box: channel_put can't change it from here",
refused:"locked", record:"channels"}`, and the core logs `refused
channel_put: channels is locked in appliance.conf`. Reading is never
refused. `settings_list` gives `records: [{kind, label, class, calls[]}]`.

### identity_get, identity_set (each service's own calls)

The calls this station answers to and identifies with in one service, from the file its table
names (`keying.identity_file`, under GALE-DIR, or `--SERVICE-own-address`; see Services). A
service whose table names no file has none, and these calls refuse it: `the S service keys
without a call of its own: its calls are the station's own address`. No service's file may be
the station's `own-address` file. The kiosk's startup call prompt saves through `identity_set`.

- `identity_get {service}` returns `{ok, service, world, file_found, addresses[], listen_only,
  own_error}` (`world` the same value, for one release). `listen_only` is true when the table's
  `listen_only_without_call` is set and no address matches its `call_pattern`. `own_error` is
  why the file could not be read, or null.
- `identity_get {}` returns `{ok, identities[]}`, one entry as above for each service whose
  table names an identity file. For one release, when exactly one service does, the reply also
  carries that entry's fields at the top, as before.
- `identity_set {service, addresses}`: `addresses` is one string, the calls separated by spaces
  or commas (`"N0CALL N0CALL@"`); each is 1 to 15 of A-Z, 0-9 and @, case-folded, duplicates
  dropped, at most 32. An empty string means no call: a service with
  `listen_only_without_call` then only listens. The core writes the service's file whole: a
  temp file renamed over it, file mode 600, folder 700. It then sends `reload-identity` to the
  scanner's control socket. Reply: `{ok, service, world, addresses[], listen_only,
  scanner_reloaded, scanner_own[]?, scanner_own_error?, note?}`. When the scanner can't be
  told, the save still stands and `note` says the scanner reads the file at its next start.
  For one release `service` may be left out when exactly one service's table names an
  identity file; otherwise it is refused: `identity_set: name the service`.

Refused: a bad address (the file is left as it was), a service with no table or no identity
file, and a service's file set to the station's own-address file.

In training (ask 39) `identity_set` checks the addresses exactly as above and writes nothing:
the identity files belong to the whole box, not the practice station, and the scanner reads
them live, so practice must never change what the real station answers to. The reply is
`{ok, training:true, service, world, addresses[], listen_only, written:false,
scanner_reloaded:false, note}`; a bad address is refused as usual. `identity_get` in training
reads the real file.

### word_feed

`{"cmd":"word_feed","service":"S","limit":50,"since":UNIX,"incoming_s":60}` returns the
ALE transmissions in the newest word logs, newest first (by start), put back together as
greybeard-ale's `lqa_db.py` does (per channel; a gap over 1.2 s starts a new one). Data link
layer: the networking controller's read-only view of what the scanner heard.

- `service` (`world` for one release): whose log this is, any service with a table. Each
  service keeps its own log (its table's `data.word_log`, or `--SERVICE-words`; see Services).
  With `service` the reply is from that service's newest log only. With no `service` the reply
  merges the newest log of every service that has a table and the station's `words` log, the
  scanner's own: each log is read once (two names for one file are one log), a word found in
  two logs (the same `unix`, dial, `type` and `chars`) counts once, from the service's log, and
  each log's words are put back together on their own, so no transmission mixes two logs. Each
  row carries its own service. The reply says `service` (null for the merge) and `world`, the
  same value, for one release.
- `transmissions[]`: `{start, end, channel, service, world, caller, called[], kind, words,
  sinad, signal_sinad_score, gaps, open, amd[]}`. `channel`, here and in `incoming` and `last_word`, is the
  word row's own `label` (the station controller's channel-table label) when the row carries
  a non-empty one, else the scan plan's name for its dial. `service` is the words' own (the scanner's `service`, or its
  `world` for one release), else the service of the channel plan's channel on that dial, else
  the log's service, else null; never a default. `world` is the same value, for one release.
  `kind` is `sounding`, `call`, `call-partial`, `call-end` or `unknown`; `gaps` counts words
  decoded across lost samples; `open` is true while the channel may still be adding words
  (5 s); `amd` holds the short text messages sent in it.
  `signal_sinad_score` is the latest valid whole-signal score in that word group
  (0–30), or 31 when it has no measurement. The decoder measures over the
  received signal under MIL-STD-188-141B Appendix A §A.5.4.1.2 and applies
  the §A.4.1.5 display scale. The existing `sinad` is the mean of the word
  estimates in the group.
- `incoming`: the newest call to one of our own addresses in that service in the last
  `incoming_s` seconds, `{caller, called[], channel, service, world, end}`, or null. A call is
  checked against the calls of the transmission's service (its identity file, else the
  station's `own-address`). `own_address_file` says whether the station's own-address file was
  found, and `identity_file` whether the service's was (null for none).
- `last_word {unix, channel, service, world, window, sinad, signal_sinad_score,
  signal_sinad_valid, engine}` carries that word's own score. Missing score
  fields in an old log are read as 31 and false. The validity flag requires
  a decoder boolean true and an integer score between 0 and 30.
  `last_hour {words, gaps,
  local, station, remote, primary, partial}` (`partial`: the log read didn't
  reach an hour back). The counts go by each word's `engine`: `station` is the
  terminal's own engine and `remote` the overflow engine, both primary decodes
  (`primary` is the two together); `local` is ale-scan's in-process fallback.
  A word with no engine named counts in `words` only. `incoming`, `last_word` and `last_hour`
  cover every log read, so with no `service` they cover the merge.
- `source`: the word log's file name (with no `service`, the station's `words` log's, null
  when it is not there). `sources[]`: every word log read, `{service, file}` (`service` the
  log's service, null for the station's log; `file` its path). `available` is false, with
  `why`, only when no log could be read. `own_address_file`.
- `own_addresses[]`: our own addresses, the calls a call to which is INCOMING (SETTINGS' Own
  addresses, MAIN's Scanning panel): first the station's own (`own-address`), `{service:
  null, file, addresses[]}`, then one `{service, file, addresses[]}` for each service whose
  table names an identity file (`identity_get` reads the same file). `file`: the file was
  found. The station's own are the calls of a service whose table names none. Sent whether or
  not a word log could be read.

### heard_stations

`{"cmd":"heard_stations","limit":200,"service":"S"}` returns `stations[]`: `{address, name,
favourite, last_heard, last_channel, heard_24h, heard, channels, best_sinad, best_signal_sinad_score, service}`,
the most recently heard first, then favourites not heard yet (`last_heard`
null). Data link layer: the networking controller's read-only view of the LQA
records. `source` is `lqa` (the LQA databases, read only; stamps before the
replay cut-off left out) or `word log` (no database readable: from the recent
calls, as `word_feed` reads them). From the word log, `last_channel` is the word row's own
`label` (the station controller's channel-table label) of the station's latest transmission
when the row carries a non-empty one, else the scan plan's name for its dial.

`best_signal_sinad_score` is the highest valid score for the station in the
recent word logs in scope, or 31 when those logs contain no measurement for
it. This also supplies the score when the other station fields come from LQA.

The databases are each service's own (`data.store`'s `lqa/lqa.sqlite`; see
Services) and the station's own (`lqa-db`). A row's service is the database's
`world` column when it names one, else, in a service's own database, that
service; a row of the station's database with no `world` has none. A file
named twice (a service's database that is the station's) is read once, as the
station's.

- `service` (`world` for one release) reads one service only: its own database,
  and the station's database's rows tagged with it. When none of them can be
  read, that service's word log.
- Without it every service is read: every service's database and the station's,
  merged, one row per station. `heard`, `heard_24h`, `channels`, `best_sinad`
  and `last_channel` count over every database read, and the row's `service` is
  that of its newest rows naming one (null when none does). The reply says
  `service` too.
- `sources[]`: every database or word log read, `{service, file}` (`service`
  null for the station's own). `why` says what could not be read.
Favourites come from the favourites file (`ADDRESS [name]` per line); the box
doesn't edit it.

### station_health

`{"cmd":"station_health"}` returns:

- `clock {set_by: wwv|gps|none, wwv {fix, fixed_at, age_s, stale (over 8 h),
  offset_ms, sigma_ms?, tcxo_ppm?, why?, sync_running, sync_min?, last_fix
  {t, block?, count_err_ms?, count_hours?}|null}, gps {available, fresh (10 s),
  age_s, fix, sats, source, host_minus_utc_ms?, uncertainty_ms?, pps_age_s?,
  device_connected?}, fitted, why?}`. The WWV band is not passed on.
  `wwv` and `gps` each carry `fitted` too, with `why` when false: `wwv` is not
  fitted when no scanner is fitted (as `scanner.fitted`) and there is no WWV
  clock file ("no WWV receiver is fitted: no scanner hears WWV"); `gps` is not
  fitted when its status file has never been written ("no GPS is read: no GPS
  status file"). A GPS whose file is there and old is `fresh` false, a fault,
  not unfitted.
  `fitted` and `why` as `status`'s `clock`: false, "no clock source is fitted:
  no scanner hears WWV and no GPS is read", on a station with no scanner and
  neither clock file; `set_by` is then `none` and is no fault.
- `health {available, state, age_s, stale (15 min), problems[]}`.
- `idle_cpu {sampled_at, process?}` reports a fresh sample from `--idle-cpu-file`
  (default `GALE/idle-cpu.json`). `process` names the process while a notice is active.
  The block is omitted when there is no current sample (over 2 min old or unavailable).
- `engine {available, age_s, stale (60 s), connected, last_frame_age_s?,
  overloads_total?, gap_visits?, local_visits?}`.
- `scanner_log {available, state: running|stopped|stale (2 min), age_s, since,
  stopped, link: up|down|null, last_visit: engine|local|null, overloads,
  restarts}`: counts since the last start, read as gale-term read them.
- `radio_table {radios[], status_at, status_age_s, status_ok, radios_why?}`:
  the station's radios, one row per row of the station controller's radio
  table, exactly as `receivers_status` gives `radios` and its status fields
  (below). Network management: no row assumes one radio.
- `radio {available, radio, why, t?}`, kept for one release while HEALTH moves
  to `radio_table`. With a station controller it is made from the same rows:
  `radio` the radios' names, comma-separated, `why` one clause per radio (its
  role, state, channel and service, else the controller's own words), `t` when
  the status was read; `available: false` with `why` before the controller has
  reported a radio. With no station controller it is the launcher's
  `radio.json`, as before (`available: false`, "no file", when there is none).
- `stale_after {clock_s, gps_s, health_s, engine_s, scanner_s}`: the limits
  the `stale` marks above are judged by, in seconds (SETTINGS' Stale after).
- `send_queue {available, why?}`: the folder the core writes each burst into
  for the station controller (`outbox`, default DB-DIR/CALL-outbox) is there.
  A link with no such folder: `available: false`, "this station's link has no
  send queue folder".
- `scan_plan {available, labels?, why?}`: the scanner plan the core names
  channels by (`scan-plan`) is there, and how many channels it labels
  (SETTINGS' Scan plan labels).
- `words_last_hour {available, words, gaps, local, station, remote, primary,
  partial, sources[], why?}`: every service the station works, counted as in
  `word_feed` with no service. The newest word log of every service with a
  table and the station's `words` log are read, each file once, and a word in
  two logs is counted once. `sources[]` is the logs read, `{service, file}`
  (`service` null for the station's own). `available` is false, with `why`,
  only when no log could be read; `why` also names a log that could not be
  read beside ones that could. On a station with no scanner fitted (below)
  and no log, `why` is "no scanner is fitted: the station controller's radio
  table has no receiver that scans".
- `scanner {reachable, state, engine, clock, fitted?, why?}` or null. When the
  station controller's `scan_status` answers with no receiver that scans (its
  radio table has no scanner-driven row: Har's controller drives a radio head
  and nothing scans), `fitted` is false and `why` is "no scanner is fitted: the
  station controller's radio table has no receiver that scans"; `reachable`
  stays false. That is the station as built, not a fault.
- `sources`: the files read, by key, `send_queue` and `scan_plan` among them.
  With a station controller `sources.radio` is "the station controller's
  status", not a file.

### captures_list

`{"cmd":"captures_list","limit":20}` returns `total` and `captures[]`, newest
first (by name, which starts with the UTC start): every recording the station
holds, from every receiver and every service. Physical and Data link: the core
only reads the recorders' folders.

Where they are read, each folder once (two names for one folder are one):

- the scanner's captures, `NAME.wav` with `NAME.json`: `captures` and
  `captures-fallback`, then each service's own folder (its table's
  `data.captures`) and its store-failure folder (`captures/` in its
  `data.fallback`), resolved as `data.word_log` is (see Services);
- each radio's recordings, `NAME.flac` with `NAME.json`, in the layout a
  receive recorder publishes (greybeard-ale `docs/rx-scheduler.md`, section
  7a): the recordings in folders below it (two down at most), their listings
  `NAME.modems.json` (or `NAME.rN.modems.json`) and payloads in `captures/`.
  These folders are `radio-recordings` (any number) and every folder directly
  under `terminal-dir` whose `captures/` holds a listing whose `recording` is a
  file under that folder. No folder name is built in.

A recording in two folders (the store and its fallback) is listed once, from
the first. Each row: `{id, name, source, service, world, stream?, size, open,
radio_stream?, fallback?, start?, seconds?, trigger?, channel?, window?,
clock?, lost_s?, modems, payloads}`.

- `id`: the recording's opaque id for `capture_audio`, `c` and 16 hex digits
  taken from the sha256 of its name (a radio's recording: of its name and
  `.flac`), so it is the same on every read and holds nothing of the name.
- `name`: the file name with no extension, with the dial a scanner writes in
  it replaced by the channel's name (as everywhere above:
  `..._<CHANNEL>_...`), so it carries no frequency. Clients name a recording
  by `id`, never by `name`.
- `source`: the radio that made it, by its name in the station controller's
  radio table, from the controller's status (null when the status does not
  settle it; `source_why` on the reply says why, and is there only when a
  recording has no `source`: a station with no scanner and an empty captures
  folder, whose one radio names every recording, has none). A scanner capture's radio is
  the receive-only radio its own driver runs (a row with a `services` list),
  when the station has exactly one. A radio recording's is its folder's
  radio (Data link), read from the radio table (`radio-table`): the row whose
  `recordings_dir` is the folder's own name, a row with no `recordings_dir`
  reading as `rx897` (greybeard-ale `docs/station-controller.md`, "Each
  radio's recordings folder"). Where more than one row names the folder, a
  row that sets `recordings_dir` comes before one that is read as `rx897`,
  then a radio the controller drives by CAT (a status row with no `services`
  list) before one its own driver runs; the one row left is the radio, and
  with more than one the folder has none. A folder that no row names is the
  station's one radio the controller drives by CAT, when it has exactly one
  (Har's older `rx897`, beside its `rx857draws`); else it has none. A row
  whose folder has no radio carries `source_why`, which names the folder and
  says why; the reply's `source_why` gives each such folder's.
- `service` (and `world`, the same, one release): the sidecar's `service`,
  else the listing's, else the service whose folder it is in, else null.
- `stream`: a radio recording's stream as its listing names it (the receive
  event log's stream, `HEAD:LABEL[:INDEX]`), null with no listing. It is the
  decoder's own word and is passed on as written: on Har the 857Draws unit's
  recorder still heads its streams `ft897`.
- `radio_stream`: the same stream headed by `source`, the radio's name in the
  controller's radio table (`draws857:park` for `ft897:park`); null when the
  row has no `stream` or no `source`. Show this one. A legacy folder's
  recordings carry their own heads (`ft897:park` in Har's `rx897`) and read
  as their radio's (`draws857:park`).
- `open`: no sidecar yet, or a radio recording's sidecar not `closed`
  (being written, or cut off). `start`: the sidecar's start (`utc_start_unix`,
  or a radio recording's `start_utc`); `seconds`; `trigger`: the scanner's
  trigger, or the radio recording's `kind` (`net`, `park`); `channel`: the
  sidecar's `label`, else (a scanner capture) its dial named; `window`, `clock`
  and `lost_s` as the scanner writes them.
- `modems`: a modem verdict listing is beside it (a radio recording's in
  `captures/`); `payloads`: the decoded payload files beside that listing.
- `fallback`: the recording is in a store-failure folder (sent when the
  station has one).

A voice decode derived from a capture, `<capture>.m<n>.melpe<rate>.wav` (n
1-11), is a decode, not a recording: it is not listed and not counted in
`total`. `folders[]`: every folder read, `{kind: scanner|radio, service,
source, source_why?, fallback, there}`, never a path; `source_why` when a
radio folder has no `source`. With `--captures-fallback` set the
reply also has `store_folder` and `fallback_folder` (each: the folder is
there), as before. It is `available` when any folder is there; with none,
`available: false` with `why`.

### capture_audio

`{"cmd":"capture_audio","id":"c0123456789abcdef","from_s":0,"max_s":30}`
returns one piece of a recording's sound, for the kiosk to play on the box's
own speakers (CAPTURES A; RX LOG's burst view). Nothing goes to the radio.

The recordings are the recorders': every one `captures_list` lists, the
scanner's WAV captures and the radios' FLAC recordings. The core only reads
them. It opens the file read only and never moves, converts, renames, writes
or deletes a recording, its sidecar or its listing. A FLAC recording is
decoded in the core (src/flac.h: every frame's CRCs checked; a frame that
fails ends the piece there), and sent as the same PCM.

- `id`: as `captures_list` gives it. The store's folder is looked in first.
- `from_s`: where to start, in seconds (default 0). `max_s`: at most this many
  seconds (default 30, at most 60). A reply also carries at most 720 KiB of
  samples, so it stays under the web port's 1 MiB frame: at the engine's
  8 kHz mono that is 46 s; at a radio recorder's 48 kHz mono, 7.6 s.
- Reply: `{ok:true, id, rate, channels, from_s, seconds, total_s, done, pcm}`.
  `pcm` is the samples as 16-bit little-endian PCM, channels interleaved, in
  base64. `seconds` is what this reply carries, whole sample frames only; the
  next piece starts at `from_s + seconds`. `total_s` is the recording's
  length; `done` is true when this piece reaches its end. A `from_s` at or
  past the end gives `seconds` 0 and `done` true.
- No file name, path, WAV header or sidecar is in the reply, and nothing of
  the channel: the engine puts the dial in the file name.
- Refused: no `id`, or no recording with it (`id: no recording with that id`);
  one still being written (no sidecar yet, or a radio recording's sidecar not
  `closed`: `that recording is still being written`); a file that isn't
  16-bit PCM WAV or 16-bit FLAC with 1 or 2 channels at 1000 to 192000 Hz
  (`not playable: ...`); a bad `from_s` or `max_s`.

### rx_log

The receive event log: one line per receive event from every decoder on the
station (greybeard-ale docs/rx-events.md, whose schema is frozen). The
decoders write it; the core reads it and passes the lines on. It writes
nothing to it and judges nothing in it.

Where, each folder once (two names for one folder are one): `modem-rx`
(default `GALE-DIR/modem-rx`; on Gangleri the store's
`greybeard-ale/gangleri/modem-rx`); when set, `modem-rx-fallback` (the
writer's fallback, `~/greybeard-ale/local/modem-rx` on the hosts); and
`modem-rx` beside every radio's recordings folder that `captures_list` reads.
Every decoder writes the log in the station's folder on
the store, `STORE/greybeard-ale/TERMINAL/modem-rx`, beside the radios'
recordings folders (greybeard-ale `docs/rx-events.md`, "Where it goes"), so a
station that sets only `radio-recordings` (Har) is read where its decoders
write. No radio or recordings folder is named. In each, the day files
`rx-YYYYMMDD.jsonl`. Lines from all are merged.

`{"cmd":"rx_log","limit":100,"stream":"rsp2","result":"real"}` returns
`{ok:true, available, lines, cursor, more, dropped?, why?}`:

- `lines`: newest first (by `t`, then the newer write first). Each is the
  line as written, with the schema's fields only: `t`, `stream`, `src`,
  `event`, and when present `waveform`, `mode`, `quality_db`, `eom`, `bytes`,
  `sha256`, `result`, `why`, `ref`, `decoder`; and the core adds `radio` and
  `radio_stream`. `radio`: the radio whose stream head the line carries, by
  its name in the controller's radio table: the radio whose recordings'
  listings carry that head, else the radio of that name; null when neither
  settles it (as for a head two radios' listings carry). `radio_stream`: the
  stream headed by `radio` (`draws857:park` for `ft897:park`), null with no
  `radio`. `stream` stays as the decoder wrote it. A line that isn't a JSON
  object with `t`, `stream` and `event` strings, or with any value that looks
  like a frequency (a number then `Hz`, `kHz` or `MHz`), is not sent;
  `dropped` counts those.
- `limit`: 1 to 500 (default 100). `more`: lines that match were left out
  (older than the last one sent, or beyond what was read).
- `stream`: one stream (`rsp2:scan:3`), or a stream's head for all of it
  (`rsp2`, `ft897`, `rsp2:scan`). A radio's name takes the lines whose
  `radio` it is, compared as `radio_stream` (`draws857`, `draws857:park`).
  `result`: one result word.
- `cursor`: give it back as `since` and only lines written after it come
  back (newest first, at most `limit`, `more` when there were more). It is
  opaque text: where each folder's newest day file had got to. A cursor
  from an older reply still works; a folder it does not name is read whole,
  within the bound below.
- Reading is bounded: the newest day files first, at most 4 MiB in all per
  read. Lines older than that are not seen, and `more` says so.
- No event log folder there: when a radio's recordings folder is there, the
  log has had no line yet (its decoder writes the folder with its first line,
  and a recording with no burst writes none): `available: true`, `lines`
  empty, and `why` "no receive event has been written yet". With no radio
  recordings folder either: `available: false` with `why`. Never an error.
  `store` as on the calls above.

`{"cmd":"rx_log","ref":"20261123T010100Z#110A.1"}` gives one burst: `{ok:true,
available, ref, lines, capture, why?}`, `lines` oldest first, every line with
that `ref` (day files from the ref's day on, at most 16 MiB). `capture` is the
recording it came from, when the folders `captures_list` reads have one that
started then (of those, the first whose listing's stream has the lines'
stream head, else the first): `{id, source, radio, start, seconds?,
channel?, burst_start_s, burst_end_s}`, `source` the head of the lines'
stream, `radio` the radio that made it as `captures_list` gives `source`
(null when the controller's status does not settle it), `id` the one
`capture_audio` takes; else null, with `why`. `burst_start_s` and
`burst_end_s`: where in the recording the burst is, in seconds from its start,
from its listing (the ref's waveform, and its index among that waveform's
verdicts); null when no listing places it. Play from `burst_start_s`. No line
with that ref: `{ok:false, error:"ref: no burst with that ref in the log"}`.

**The receivers' lines.** `rx_log` carries what the decoders wrote, and only
that. A receiver with no line in the log has no decoder writing one: the
scanner's captures are written to it by greybeard-ale's verdict hook with
its events on (`GALE_RX_EVENTS=1`, docs/rx-events.md, "What modem_verdict
writes"). The core does not make lines from the captures' listings: that would
be a second writer of greybeard-ale's frozen log, with its own times, and
lines told twice once the hook writes them.

### receivers_status

`{"cmd":"receivers_status"}` returns `{ok:true, radios:[...], status_at,
status_age_s, status_ok, radios_why?, receivers:[...], store?}`. Network
management: where each radio is, by label, never by frequency. The core
decides nothing here: each row is what the station controller reports in its
`status` (greybeard-ale `docs/station-controller.md`), read from the report the
core already polls on `controller-socket`. No field, row or screen assumes one
radio: a radio is a row in the controller's radio table.

`radios`: one row per row of the controller's `status.radios`, in its order:

- `radio`: the controller's name for it in its radio table.
- `roles`: what the radio does, `transmit` and `receive` in that order, each
  when the radio table's (`radio-table`) row for it says so in its `transmit`
  and `receive` columns: `["transmit","receive"]` for the FT-897D and the
  857Draws unit, `["receive"]` for the RSP2. Where the radio table can't be
  read or has no row of that name, from the controller's status alone, which
  says only `transmit`: `["transmit"]` or `["receive"]`, and `roles_why` says
  so. `roles_from`: `radio table` or `status`.
- `receive`, `ptt`: the radio table's `receive` (a row that leaves it out:
  true unless its `hfChannelType` says otherwise) and `ptt` (the program that
  keys it: `gale-key`, the 857Draws unit's `draws-send`), null where the radio
  table can't be read, has no such row, or the row names no `ptt`. A transmit
  row whose `ptt` is not `gale-key` keys some other way than gale-key.
- `scans`: true for the radio the scanner runs (the receiver the controller's
  `scan_status` names, else the receive-only radio its own driver runs), false
  for every other row. Read it, not "a driver that does not transmit": a
  receive-only radio the controller drives by CAT names a driver and does not
  scan.
- `role`: kept for one release while the kiosk moves to `roles`. It says only
  whether the radio transmits: `transmit` when the row's `transmit` is true,
  else `receive`. A radio with `role` `transmit` may receive as well; read
  `roles`. `transmit` as the controller gives it.
- `driver`: the program that drives it: the radio table's `driver` (`gale-rx`,
  `draws-unit`, `ale-scan`), else the one the controller's status names (its
  own CAT radio's row names none); null when neither does.
- `channel`: the channel label it reports (`radioChannel`), null for none; a
  label that names a frequency is never passed on.
- `service`: that channel's service, null for none.
- `state`: from the controller's `source`: `net` (`schedule`), `parked`
  (`park`), `claimed` (`claim`), any other word as it is; null when it gives
  none. `since`: when it went there (the controller's UTC text), null for none.
- `mode`: the mode the controller read back by CAT on its last tune of the
  radio (`radioMode`, a mode name such as `DIG`, never a dial), when its row
  carries one. Otherwise `mode` is null and `mode_why` says why, as far as the
  row tells: a row with no `radioMode` at all (an older controller), "the
  station controller's status does not report a mode"; a row with no CAT (it
  has a `services` list: the RSP2, driven by its own driver), no mode is read;
  a row whose `why` names CAT-DESYNC, CAT stopped until a restart; a CAT row
  that names its driver with no channel yet, not tuned yet. The CAT radio's
  own row cannot tell the last two apart (both null the channel), so it says
  either.
- `claim`: the claim that holds it, `{claim, owner, service, kind, priority,
  since, keyed}` as the controller gives it, or null; `keyed`: the row's
  `radioKeyed`.
- `why`: the controller's own words for the row, when it gives them ("" none).
- `age_s`: seconds since the controller's status this row came from was read
  (the same for every row: `status_age_s`).

`status_at` is when that status was read (unix seconds), `status_age_s` its age,
null both before the first answer. `status_ok` is false when the last read did
not answer: the rows are then the last answered status's, as `age_s` shows.
With no `controller-socket`, or no answer yet: `radios` is empty and
`radios_why` says why.

`receivers`: one row per radio that receives (`roles` has `receive`; with
`roles_from` `status`, which does not say, every radio), in the order of
`radios`, named by the radio, never by a fixed word:
`[{radio, receiver, streams, available, state?, label?, service?, why,
since?}]`. With no `radios` row (no controller, or none answered yet), the
radio table's rows that receive, each `available: false` with why; with
neither, `receivers` is empty and `receivers_why` says why.

- `radio`: the radio's name in the controller's radio table. Key rows by it.
- `streams`: the stream heads its recordings carry (the receive event log's
  word for it), read from the newest listings of every recordings folder
  that is this radio's (as `captures_list` gives each folder its `source`),
  newest first: `ft897` for the FT-897D; `draws857` and `ft897` for Har's
  857Draws unit, from its `rx857draws` and its older `rx897`. Empty when none
  is read, or when no folder is the radio's. `rx_log` lines with one of these
  heads carry this `radio`.
- `receiver`: kept for one release while the kiosk keys on it (RX LOG's
  receivers, MAIN's strip, RADIO's plan window): the first of `streams`, else
  the radio's name. On Gangleri the rows are `rsp2` and `ft897` as before; on
  Har the one row is `draws857`, radio `draws857`, while its newest
  recordings are headed so.
- The radio the scanner runs (the receiver the controller's `scan_status`
  names, else the receive-only radio its own driver runs): from the scanner's
  status, as before. `state`: `scanning`, `held`, `recording`, `wwv`,
  `starting` or `stopping`, the scanner's state in those words; `label`: its
  plan and window, `PLAN:WINDOW`; `why` in words. The scanner not answering:
  `available: false` with `why`.
- Every other radio: from its own row of the controller's status. `label`
  (its `channel`), `service`, `since` and `state` as in `radios`. The
  controller not answering yet, or no channel reported: `available: false`
  with `why`.

## Keys, cards and signatures

docs/crypto.md explains each of these. Key and passphrase text is wiped from
memory after use and never written to the log.

### What parse_traffic adds

- `digest`: `pass`, `fail` or `none`. On `fail`, `possibly_garbled` is true and
  `repeat_request` holds a ready SVC request: `template`, `to_station`, `refs`
  and `svc_text`, for `compose_form`/`compose_send`.
- `signature`: `good`, `bad`, `unknown` (no card held for the signer) or
  `none`; `signer`, and `signer_checked` (that card was checked by voice).
- For codress: `codress` is true, `codress_key` is the indicator, and
  `deciphered` says whether this station read it. When it did, the fields
  describe the inner message, `inner_digest` is its digest check, and the
  outer digest stays in `digest`. When it didn't, `why_not_deciphered` says
  why.

### Net keys

- `key_import {text}`: loads a key tape. Returns `net`, `tape`, `added`,
  `already`, `expired`, `compliance` and `cnsa2_compliant` (the CNSA 2.0
  label below).
- `key_open {id | text}`: opens a sealed key tape (from a stored message or
  pasted text) and loads it, if its sender is named a keymaster here. Returns
  the same as `key_import`, plus `from` (the keymaster) and `from_checked`.
  Its `compliance` is always `not CNSA 2.0 compliant`.
  Given the id of one part of a long tape, it gathers the set; with parts
  missing it returns `ok` false, `error`, `tag`, `from`, `parts`, `have`,
  `missing_parts` and `id`.
- `keys_list`: `keys`, each with `indicator`, `net`, `tape`, `from`, `until`,
  `state`, `check` (to read by voice), `cipher` (the module the key is for),
  `usable` (false when that module isn't in the slot), `compliance` and
  `cnsa2_compliant`.

**CNSA 2.0 label.** Every key reply carries `compliance`, in plain words to
show beside the key as it is, and `cnsa2_compliant`, the same as a bool:

| `compliance` | When |
|---|---|
| `CNSA 2.0 compliant` | A pna-aes (AES-256) key from a plain key tape loaded by hand (`key_import`, `keys import FILE`), whose `COMPLIANCE` line says compliant. No public-key step. |
| `not CNSA 2.0 compliant` | Anything else: a tape opened from a sealed copy (`key_open`, a handout's tape), over the air or on a stick; the keymaster's own copy from `net_tape`; a key on a tape for another cipher; a tape with no `COMPLIANCE` line; a key held before the label. |

The label comes from the route the station saw; a tape's own line can lower
it, never raise it. A key held compliant that arrives again by another route,
or whose tape this station seals with `tape_seal`, becomes not compliant.
Nothing is blocked by the label: every key sends and reads as before. It
only shows which keys a recording of today's sealed traffic could expose
later (record now, decrypt later). docs/crypto.md has the rule.
- `key_zeroize {which}`: wipes one key (`QXR01`) or a whole tape (`QXR`).
  Returns `zeroized`, the count.

Checked against the code at this tip (ask 39): every shape above is what the
core answers. Two things changed since fb1ec9f. In training these four calls
work on the practice station's own keyring (DB_DIR/CALL.training/), never the
real one, and each reply carries `"training":true`. A call that carries a
`service` (or `world`) that no service table defines is refused before it
runs (see Services).

### This station's keys

- `station_card {out}`: `station`, `fingerprint` and `card`, the text to
  hand out. `out` writes the card to a file too (a stick) and returns
  `written`.
- `station_backup {passphrase, out}`: `backup`, the station keys and held cards
  enciphered with the passphrase (12 characters or more), and `cards`, the
  count. `out` writes it to a file and returns `written`.
- `station_restore {text | file, passphrase}`: puts a backup back. It must be this
  station's. Returns `fingerprint`, `cards` (restored), `saved` and `age_days`
  (for dated backups) and `refused`.
- `rally_status`: for a box coming back on a bad day. `station`,
  `fingerprint`, `keymasters` (each `station`, `fingerprint`), `cards`,
  `keys_now` (each `indicator`, `net`, `check`, `compliance`,
  `cnsa2_compliant`), `undecided` (keymasters
  waiting on the member's answer, each `station`, `fingerprint`, `question`)
  and `next`, the step to take. When a keymaster is waiting, `next` asks about
  it first.

### Other stations' cards

- `card_import {text | id | file, source, replace}`: loads a card from text,
  a stored message or a file. Returns `station`, `fingerprint`, `result` (`added`, `same`
  or `replaced`), `checked` and `next`. A different card for a station already
  held is refused unless `replace` is `Y`.
- `cards_list`: this station and its `fingerprint`, and `cards`, each with
  `station`, `fingerprint`, `checked`, `keymaster`, `source` and `added`.
- `card_check {station, fingerprint, keymaster}`: marks a card checked when the
  fingerprint read back by voice matches. Case and spaces don't matter. With
  `keymaster=Y` it is also the member's acceptance of that keymaster, as
  `keymaster_accept`, and returns `handouts` the same way.
- `card_keymaster {station, keymaster}`: names a checked card a keymaster
  (`keymaster=N` takes it back). Only a keymaster's sealed tapes open here.
- `handout_import {text | id | file | packet, replace}`: loads a member handout, new or stale.
  `packet` is the path of a packet folder (`handout.txt`, and `cipher/` when
  the net uses another cipher module); the module is installed only when its
  set hash matches the handout's signed `CIPHER` line. Also returns `cipher`
  (the module the handout names, when it names one) and `cipher_installed`.
  It must be for this station and signed by its issuer. A different card for
  a station already held needs `replace=Y`. Loading it names no keymaster:
  `keymaster_choices` has one entry per keymaster line, each `station`,
  `fingerprint`, `choice` (`accepted`, `refused` or `undecided`) and, when
  undecided, `question` to put to the member ("NCS-A K7QM 2XRD 9FTA HW3C wants
  to be your keymaster. Accept?"). While the issuer is undecided the handout
  waits on the box (`waiting_on_member` true): no tape is opened, no cipher
  module installed, and its member cards are held unchecked. If the issuer
  was refused, nothing from it is kept. The keymasters' cards are held checked
  once the member accepts. Returns `net`, `by`, `issued`, `cards`, `stale`,
  `keymasters`, `keymaster_choices`, `waiting_on_member`, `tape_opened` (with
  `added`, `already`, `expired`, `compliance` and `cnsa2_compliant` when it
  opened: a handout's tape is sealed, so not CNSA 2.0 compliant), `next` when
  there's a step to take, and `refused`.
- `card_send {to}`: sends this station's card as a plain message. Returns `id`.

### Choosing keymasters

The member chooses whose tapes this box takes (docs/crypto.md, Choosing your
keymasters). These are the calls a panel needs to put that choice to them.

- `keymaster_accept {station, fingerprint, how}`: the member accepts
  `station` as a keymaster. `fingerprint` is the one read back by voice (or
  in person; `how` is `by voice` or `in person`, for the log) and must match
  the card held. Marks the card checked and keymaster, clears any refusal,
  and loads every handout waiting on that station. Returns `station`,
  `keymaster` (true) and `handouts`, one handout reply (as
  `handout_import`) for each that was waiting.
- `keymaster_refuse {station}`: the member refuses `station`. Its keymaster
  mark comes off, the refusal is kept against its fingerprint, and handouts
  waiting on it are dropped. Returns `station`, `keymaster` (false),
  `handouts_dropped` and `next`.
- `keymaster_list`: `accepted` (each `station`, `fingerprint`, `source`),
  `refused` (each `station`, `fingerprint`) and `undecided` (each `station`,
  `fingerprint`, `from_handout_by`, `question`).

### Startup bundles

The station book, channel designators, net schedules and link formats, signed
by the station that made them (docs/crypto.md, Startup bundles). The core
holds no frequency, so a bundle it makes carries none (`frequencies` is
`none_held`), and one it loads that carries sealed frequencies or channel
modes has them left unread (`frequencies` is `not_opened`, with `note`: they
are the station controller's). A channel a bundle names that this box does
not hold is added with the bundle's service, its designator and use;
`need_frequency` is always empty. No frequency is ever in the clear, in a
reply or in the log. A bundle never changes a
card, key or keymaster.

A bundle is one service's. `bundle_make`, `bundle_send` and `bundle_load` need
`service` (`service: name the service the bundle is of`): a bundle made holds
only that service's book entries and channels, and a bundle loaded puts its
entries in that service, and leaves alone a book entry or channel this station
keeps for another service (named in `problems`).

- `bundle_make {label, out, for}`: builds this box's bundle. `out` is a file
  path to write it to (a stick). `for` makes that member's copy, with the
  frequencies sealed to its card when the card is held and checked here.
  Returns `tag`, `by`, `fingerprint`, `made`, `book`, `channels`,
  `schedules`, `links`, `forms` (counts; forms changed from the built-ins
  ride along), `bytes`, `parts` (on the air), `for`,
  `frequencies` (`sealed`, `no_card`, `card_not_checked`, `none_held`, or
  `not_sealed` with no `for`), `frequencies_sealed` (count), `text`,
  `written` when `out` was given, `next` when the copy has no frequencies,
  and `changed`: what was cut or left out (characters the radio can't send,
  frequency-like text).
- `bundle_send {to, label, text | file}`: sends a bundle to each station in
  `to` (calls, spaces or commas) as signed plain traffic, in parts when it
  is large. With `text` or `file` it sends that bundle as it is; otherwise
  each station gets its own copy, as `bundle_make for=`. Returns `by`,
  `parts` (total), `sent` (each `station`, `tag`, `parts`, `frequencies`,
  `ids`), `tag` when one bundle was given, and `failed`.
- `bundle_load {text | file | id, accept}`: loads a bundle. From `id`, every
  stored part with the same tag and signer is gathered; with parts missing it
  returns `loaded` false, `tag`, `from`, `parts`, `have`, `dropped`,
  `missing_parts` and `next`. Always returns `tag`, `by`,
  `fingerprint`, `signer` (`own`, `checked`, `unchecked`, `unknown` or
  `different`, when the card in the bundle isn't the one held), `label`,
  `made` and the counts. From a signer this box hasn't checked, without
  `accept=Y`, it returns `loaded` false, `needs_yes` true and `question` to
  put to the member, and changes nothing. Loaded, it returns `loaded` true,
  `signer_checked`, `book_added`, `book_replaced`, `book_same`,
  `schedules_added`, `schedules_replaced`, `schedules_same`,
  `channels_updated`, `links_set`, `for`, `frequencies` (`opened`,
  `sealed_to_other`, `not_opened`, `none_for_you` for a copy made for this
  station without them, or `none`), `frequencies_added`,
  `frequencies_changed`, `frequencies_same`, `frequencies_kept` (held here
  on another frequency and kept, because the signer isn't checked),
  `forms_added`, `forms_replaced`, `forms_same`, `forms_kept` (changed on
  this box, so kept) and `forms_held` (not taken: the signer isn't checked),
  `need_frequency` (designators this box still has no frequency for),
  `problems` and `next`. A bundle that was changed is
  an error.

### Parts of long tapes and bundles

A tape or bundle over 6000 bytes goes as numbered, signed parts
(docs/crypto.md, Parts).

- `parts_list {all}`: `hold_s`, `sets` and `requests`. Each set has `kind`
  (`tape` or `bundle`), `tag`, `from`, `parts`, `have`, `state` (`waiting`,
  `dropped`, or with `all=Y` also `complete`), `missing`, `id` (a part, for
  `key_open`, `bundle_load` or `parts_request`), `drops_in_s` while waiting,
  and `dropped_parts` and `refused_parts` when there are any. `requests`
  lists the requests that came in and are still open (all of them with
  `all=Y`): each has `id`, `from`, `kind`, `tag`, `missing` and `states`, one
  per part: `waiting` (in the queue), `held` (for a net slot), `sent`,
  `flagged` (asked again after resends), `not_ours` (never sent to that
  station) or `unchecked` (the signature can't be checked here).
- `parts_request {id}`: asks the set's sender for the missing parts, by
  number, in a signed message. Returns `to`, `tag`, `id` (the request sent)
  and `asked`.
- `parts_resend {id} | {to, tag, parts}`: sends parts again, for a request
  that came in (`id`; its signature must check) or as named (`parts="2 4"`).
  Only to a station they were sent to before. Returns `to`, `tag`,
  `resent` (each `part` and `id`), `not_found` and `failed`. Serves a flagged
  request too, by hand.
- `parts_queue`: the resend queue, pooled. Returns `summary` (one line for the
  operator), `sends`, `stations`, `items` (each `kind`, `tag`, `part`, `to`:
  a station or `ALL` when several asked, and `asked_by`), `flagged` (each
  `station`, `tag`, `part`, `request`), `held` (each `id`, `tag`, `part`,
  `goes_at`), `unchecked`, `not_ours`, `per_hour`, `sent_last_hour`, `room`
  (-1 with no cap), `emcon`, and `rows` for the RESENDS screen: one per
  request a station sent (signed, for parts this station sent it), at most
  `limit` (default 100), open ones first. Each has `request`, `message` (the
  first part this station sent of that block, to open in MSG-VIEW), `kind`,
  `tag`, `title`, `station`, `parts` ("2 4"), `asked`, `age_s` and `state`:
  `WAIT` (can go now), `HELD-EMCON`, `HELD-CAP` (past this hour's room),
  `FLAGGED` (asked again after two resends), `HELD-NET` (held in the outbox
  for a net slot), `SENT` or `DROPPED`.
- `parts_queue_send {when, net, request}`: sends the queue, or with `request`
  only the parts that request asked for (its flagged parts too: the
  operator chose to), each still pooled with every station asking for the
  same part. Returns `request` when given. `when=NOW` (the default;
  refused during EMCON) or `when=NET` with `net` naming a net on the schedule
  (default: the next to sit); parts for a slot still to come are held and go
  out when it starts. Up to the hourly cap. Returns `when`, `net`, `goes_at`,
  `sent` (each `id`, `tag`, `part`, `to`, `stations`), `sends`, `stations`,
  `held`, `left_for_cap` and `room_at` when the cap held some back, `failed`
  and `left` (what stays in the queue).
- `parts_queue_drop {request, part}`: drops a request's parts still waiting
  or flagged (one of them with `part`): they won't be resent. Returns
  `request`, `station`, `dropped`. Refused when nothing is left to drop.

### Keymaster

- `net_tape {net, start, days, period_hours, members, keymasters, send, handouts, out}`:
  makes a tape for `net` (`start` is YYYYMMDD or YYYYMMDDHHMM UTC, default
  today 0000Z; 31 days of 24-hour keys by default), loads it here, and seals a
  copy to each station in `members` (calls or station-book names, spaces or
  commas). `keymasters` names alternates: they get the tape too, and are named
  keymasters on every handout. Returns `net`, `tape`, `sealed` (each with
  `station`, `checked` and `text`, plus `id`, `parts` and `ids` when `send`
  is `Y`: a tape over 6000 bytes goes in numbered parts) and `no_card`
  (members whose card isn't held). `send=Y` only queues the copies: each one
  (each part of a long tape) is written to the outbox and stays `written`
  until the operator's y (`key_prepare`, `key_confirm`) hands that one down.
  No copy carries a standing mode, so no standing grant (`machine`, `routing`,
  `auto_qsl`) keys it. With `handouts=Y` it also returns
  `handouts`, each with `station`, `has_tape`, `alternate` and `text`
  (docs/crypto.md). `out` is a folder (a stick): each handout is written
  there as `HANDOUT-<STATION>.TXT`, given as `file`, and implies
  `handouts=Y`.
- `tape_seal {text, to}`: seals a tape made with `pna-keymaster` to one
  station. Returns the same shape.

### The cipher slot

docs/cipher-slot.md is the spec.

- `cipher_status`: what is in the slot. `usable`, `name`, `version`,
  `builtin`, `output` (`bytes` or `text`), `key_bytes`, `source` and
  `set_hash`; `why` when the slot is empty (an installed module changed or
  won't load, so codress is off).
- `cipher_install {path}`: installs the module in a folder (`module.so` and
  `lib/`, or a packet folder holding `cipher/`). It must pass every slot
  check. Returns the same as `cipher_status`.
- `cipher_remove`: takes the installed module out; `pna-aes` is back in the
  slot. Keys for the removed module stay held but aren't used. With no module
  installed it answers `ok` false, `error` "no installed cipher module".

`cipher_install` and `cipher_remove` are refused in training (the slot is the
real station's). `cipher_status` there describes the practice station's slot,
which always holds `pna-aes`.

## Working with MSC stations

See `docs/cp-link.md` for what these follow from.

### States

Outgoing: `queued`, `sending`, `sent`, `acked`, `failed`, and:

- `unacked`: went out 1 + `ack_retries` times with no ack. Goes again by
  itself when its station is heard. On a station whose keys go through the
  station controller or gale-key, the operator's own message (no standing
  mode) is `unacked` after its first send with no ack: written again it would
  only wait for a y nobody asked for, and show as `written` though it went. It
  stays `unacked`, also when its station is heard, until the operator requeues
  it. An automatic send under a standing mode goes again as before.
- `written` (greybeard modem): the burst is in the outbox but nothing has
  keyed it yet. The core asks gale-key to key it: on the operator's y, or by
  itself under a standing mode (see "Keying: the core asks gale-key"). It
  becomes `sent` only when gale-key's key result says it was keyed, and
  `failed` ("not keyed: why") when gale-key refused. See "Transmit: written,
  then sent" below. `cancel` and `requeue` work on it.
- `held`: the operator held it.
- `cancelled`: the operator cancelled it.
- `expired`: still not through `--expire-h` hours after it was filed.
- `failed` also covers a message that waited `--link-wait` seconds for a link.

Incoming: `received`, and:

- `overheard`: traffic for another station.
- `garbled`: a copy that failed its check, or was cut short. Not acked.

### emcon

`{"cmd":"emcon","on":"Y"}` → `{"ok":true,"emcon":true}`. Nothing is sent,
acks included, until `{"cmd":"emcon","on":"N"}`. Without `on` it only reports.
It holds across a restart.

### hold, release, cancel, requeue

`{"cmd":"hold","id":"NCS-A-12"}` → `{"ok":true,"id":"NCS-A-12","state":"held"}`

- `hold`: a queued message waits until released.
- `release`: a held message goes back in the queue.
- `cancel`: a queued, held, written, sent, unacked or failed message never
  goes again. Not while it is on the air.
- `requeue`: an unacked, failed, cancelled or held message goes again with
  fresh counts. A receipted message is refused and nothing changes:
  `"receipted by <by> at <time>: next hop receipted"`.
- `requeue` of a written message the station controller has already been
  handed (the operator's y was answered and its result is not in) is refused:
  `"<id> has been handed to the station controller; wait for its result"`. A
  requeue then would key the same message twice. When the result comes back
  (keyed, refused, or unknown) the message moves on and `requeue` works.
- `cancel` of such a message is allowed, and is the way out when no result
  comes. It cannot stop a key already under way. The log says the message had
  been handed to the station controller: check it before requeueing a
  cancelled one.
- After a `release` or a `requeue` the message is the operator's own, even
  when it was an automatic send (machine, routing, auto-QSL): no standing
  grant keys its new burst, only `key_prepare` and the operator's y.
- A message that `release` or `requeue` took from `held` is held again when
  its y is answered n (`key_cancel`), expires unanswered, or its connection
  closes, while it is still written and not handed down: it is `held`, as
  before the release, and may be released again. On the y it is keyed, as
  before. A message requeued from any other state stays written after an n.

Each gives `"ok":false` with an `error` when the message can't take that step.

### link_format

`{"cmd":"link_format","station":"STA-C","format":"plain"}` →
`{"ok":true,"station":"STA-C","format":"plain","links":[{"station":"STA-C","format":"plain"}]}`

How the core talks to a station: `pna1` (the default, framed and acked) or
`plain` (the message text alone, for an MSC station). Without `format` it
reports. ALL can't be set.

## ACP 127 handling: orderwire, raw receive log, overdue, files

More in docs/cp-link.md, "ACP 127 handling".

`{"cmd":"orderwire","to":"STA-B","text":"QSL QRU"}` → `{"ok":true}`: one
line of printable text, at most 512 characters, sent as typed ahead of
traffic. No `to` means ALL. It goes in `service` if given, else the service
of the station it goes to in the book, else the service this station
receives in, from this station's address there (Services, "Each service's
address on a send"); a crossing, or a service with no address of its own, is
refused. The log says `orderwire to STA-B queued, from <address> in the S
service`, then `orderwire to STA-B: QSL QRU`.

`{"cmd":"rx_raw","limit":4000}` → `{"ok":true,"text":"== 2026-11-24T04:10:00Z 20 bytes\nSTA-B DE STA-C QRV\n..."}`:
the end of today's raw receive log, non-printing bytes as dots. Empty when
the log is off.

`{"cmd":"overdue"}` → `{"ok":true,"ids":["STA-A-12"]}`: messages past their
handling time and still queued, held or unacked.

`send_file` takes the same fields as `send_acp127`, plus `file_name` (1 to
40 bytes, no slash) and `file_b64` (the file, base64). Any `text` goes
before the file. The reply is `send_acp127`'s.

`{"cmd":"get_file","id":"STA-A-12"}` →
`{"ok":true,"name":"net-log.txt","size":300,"file_b64":"..."}`, or an error
saying why the file can't be read (no file, cut short, wrong size or CRC).

`requeue` takes an `expired` message too.

## BBS: machine mode, guard list, routing

The core side of the BBS-SETUP, BBS-GUARD and BBS-ROUTES screens
(docs/gale-term-mm-bbs-screens.md, section 3). Code in src/bbs.h. State lives
in the station's database (`bbs_*` tables). All of it is off until the
operator turns it on.

Nothing here keys the radio by itself unless the operator turned machine mode
on (and routing on, for routed traffic). Every automatic send is refused or
waits while EMCON is on, counts against `auto_per_hour`, and goes into the
ordinary queue, so it shows in the Out Box and Activity and goes out the
pinned transmit route. A command heard while machine mode was off is never
answered later.

Each automatic send carries its standing mode: routed traffic `routing`, a
QSL receipt `auto_qsl`, every machine-mode answer `machine`. Its burst is
keyed only while the core holds that mode on, which takes the operator's y
(`standing_prepare`; see "Keying: the core asks gale-key"). `bbs_set`
turning `machine_mode` or `routing` off, or `ack` to `off`, turns the matching
standing mode off and tells gale-key to revoke it. Turning one on grants
nothing by itself.

### Settings

- `bbs_get` returns the settings: `machine_mode`, `suffix` (`-CM`),
  `machine_call` (this call with `-CM`), `accept`, `ack`, `ack_delay_ms`,
  `ack_to`, `commands_ct_only`, `max_errors`, `accept_malformed`,
  `zee_multi`, `zee_max_bytes`, `data_rate_bps`, `duty_s`, `zee_limit` (the
  ZEE answer size used), `remote_sync`, `duplicates` (the rule, as text),
  `purge_days`, `auto_mark_days`, `auto_per_hour`, `auto_sent_last_hour`,
  `routing`, `broadcast_ri`, `version`, and `auto_send` with
  `auto_send_why_not` (empty, or `machine mode is off`, `EMCON is on`,
  `the hourly cap of N automatic sends is used up`, ...).
- `bbs_set` takes any of those keys and returns the same reply. A bad value
  refuses the whole call and changes nothing.

| key | default | values |
|---|---|---|
| `machine_mode` | false | answer `-CM` commands |
| `accept` | `calls` | `calls` (traffic to this call), `calls_ris` (and RIs on the guard list), `all` (everything heard) |
| `ack` | `auto` | `auto` sends a QSL receipt for plain ACP 127 traffic received, `off` |
| `ack_delay_ms` | 2000 | 0 to 600000 |
| `ack_to` | empty | empty is the sender; a call. Never `ALL` |
| `commands_ct_only` | true | act on commands only when they came enciphered |
| `max_errors` | 3 | a message with more parse warnings isn't held |
| `accept_malformed` | false | hold those anyway |
| `zee_multi` | false | ZEE may send more than one message |
| `zee_max_bytes` | 0 | 0: worked out from `data_rate_bps` x `duty_s` / 8 (256 to 8192) |
| `data_rate_bps`, `duty_s` | 600, 120 | for that |
| `remote_sync` | false | refused either way for now |
| `purge_days`, `auto_mark_days` | 30, 0 | `purge_days` is the age `purge` uses (In box, below); `auto_mark_days` is stored, not acted on yet |
| `auto_per_hour` | 12 | automatic sends an hour, all kinds; 0 is none |
| `routing` | false | send matching traffic on by the rules |
| `broadcast_ri` | empty | struck from routed traffic, never picks a route |

### Machine commands

Another station sends an ACP 201 line to an address of this station's (its
call, or a service's own address) with `-CM`:
`AAM499-CM DE AAR9AA // QRU // 1737Z K`. Enciphered, it is a codress message
whose text starts with that line; the compose form takes no `//`, so single
slashes (`AAM499-CM DE AAR9AA / QRU / 1737Z K`) are read the same. The answer
goes to the sender as one block: `HHMMZ`, `DE <address>-CM` (the address the
command was sent to), the lines, `AR`.

- `VER`: `VER PNA MESSAGE CORE BBS 1`.
- `QRU [pattern,...]`: what is held here for those calls or RIs (default: the
  sender). `QTC n [patterns]`, then one line each:
  `n - <lines> <originator> #<serial> <filed> ---> <recipients>`. `QRU` when
  none. Lines the sender has QSL'd aren't listed again.
- `ZEE n[,n...] [COMP]`: sends lines of the sender's last list. With
  `zee_multi` off, the first only, and it says so. Long answers come as pages
  of at most `zee_limit` bytes, each starting `PAGE k OF m`. `[COMP]` is
  noted; this station sends uncompressed.
- `ZDK [n]`: page n of the last ZEE answer again (all pages with no n).
- `QSL n[,n...]`: marks those lines QSL by the sender. No answer.
- Anything else, or a plain command with `commands_ct_only` on, gets one
  `ERROR ...` line saying why.

`bbs_qsl {id}` returns `by`, the stations that sent QSL for that message.

### Guard list and RI alias map

- `guard_list` returns `items`. `guard_set {items}` replaces the list (comma
  list; an empty string clears it). A `-CM` call is refused.
- `alias_list` returns `aliases`, each `ri` and `members`.
  `alias_set {ri, members}` (members separated by `;`), `alias_del {ri}`.

### Routing rules

Each rule: `id`, `pos`, `match` (RI, partial RI or call; `*` at the end says
the same), `route` (a name), `ale` (ALE addresses in calling order), `key`
(our cipher: a key indicator or net name; empty sends as received), `sched`
(empty or `HHMMZ`; a time that has passed today means tomorrow), `compress`
(noted, sent uncompressed), `mark_processed` (default true). First match by
position wins.

- `route_list` returns `routing`, `broadcast_ri`, `auto_send`,
  `auto_send_why_not`, `rules`, and `routed` (the last 20: `msg_id`, `rule`,
  `state` `due`/`queued`/`refused`/`failed`, `out_id`, `due`, `ale_pos`,
  `processed`, `why`). `ale_pos` is which of the rule's ALE addresses it is
  on (0: the first). Each rule also has `service`, which is stored. A rule
routes only traffic of its own service (see Services).
- `route_set {id?, service, match, route, ale, key, sched, compress,
  mark_processed}` adds a rule, or changes rule `id` keeping what isn't
  named. Returns `id`. Needs at least one ALE address; an unknown key is
  refused.
- `route_del {id}`, `route_move {id, dir}` (`up` or `down`) or
  `{id, to}` (a position).
- `route_rerun {dry_run}` runs the rules over held traffic not routed yet.
  A dry run unless `dry_run` is `false`. Returns `dry_run`, `count`, `items`
  and `auto_send_why_not`.

A routed message goes to the rule's first ALE address with the broadcast RI
struck off; the log names the whole calling order. When the copy to one
address fails, expires or goes unacked, the rule's next address is called
with the same message (the unacked copy is cancelled first to prevent
sending on both routes), and `ale_pos` moves on. A next-hop receipt closes
that forwarding attempt, so the BBS keeps the copy and stops calling
alternative addresses. The log records this once. An address the route
function refuses (this station, or a station of another service) is passed
over for the next. When no address is left, the routed message is `failed` with why; a
last copy that is unacked is left as it is, so it still goes if that
station is heard. With `key` set, plain
traffic is enciphered in our cipher slot first (it needs a date-time group
line). Traffic this station originated isn't routed.

## In box: the message screens (MSG-INBOX, MSG-PENDING, MSG-VIEW, MSG-SEARCH, MSG-ACTIVITY, MSG-REPORTS)

The core side of docs/gale-term-mm-bbs-screens.md, section 3. The operator's
marks (read, processed, discarded, QSL, tag, a corrected copy) are kept in
the station's database (`inbox_flags`); the message as received is never
changed. Each mark is written to the message's own events. Training mode
answers these calls from the practice store.

Principle 5: nothing here keys the radio by itself. `retransmit` needs
`confirm=Y`, and `qsl` queues a receipt only with `send=Y`. Both go into the
ordinary queue, so EMCON holds them and they show in the outbox. A discarded
message is no longer held for the BBS (QRU never lists it).

### In-box row

`list {dir:"in"}`, `pending` and `search` return rows:
`{"record","id","direction","dtg","prec","from","to","serial","type","state","core_state","mine",
"read","processed","discarded","delivered","delivery_state","format_error","enciphered","tag","corrected","created_at","qsl":[...],
"frame_ack","frame_ack_reason","receipt_id","takes_receipt","receipt_for","receipted","receipt"}`

- `state` is the row label, first that applies: `DISC` (discarded),
  `HOPRCPT` (next hop receipted), `FWDQ` (queued for forwarding),
  `PROC` (processed), `QSL` (a QSL from this station or by machine command),
  `READ`, `NEW`. `processed` still records processing independently.
  `core_state` is the store's state (for example, `received` or `unacked`).
- `delivery_state` is `next_hop_receipted` for an outbound copy with a
  receipt or the inbound row routed to that copy, `forward_queued` for an
  inbound row with a queued forwarding copy and no next-hop receipt, and
  `unconfirmed` otherwise. `delivered` is reserved for confirmed
  addressee delivery and currently stays false.
- `record` is the row number (MM's record #). `dtg` is the message's DTG, its
  time filed, or when it came in. `type` is the USMTF MSGID type, if any.
- `mine`: addressed to this station (not overheard). `format_error`: heard
  damaged (`garbled`); these are on the errors list.
- `qsl` names the stations that QSL'd it.
- `frame_ack` and `frame_ack_reason`: what became of the frame ACK, as on
  `qsl` (below).
- `receipt_id`: the live receipt `qsl` queued for it, "" for none (see
  `qsl`, below).
- `receipt_for`: on a received receipt, the message of ours it answers, ""
  for none. `receipted` and `receipt`: on a message of ours (`list
  dir:"out"`), its receipt back from the station it went to. Both are as on
  `list` and `get` ("A receipt back: `receipted`", above).
- `takes_receipt`: `qsl` with `send=Y` would queue a receipt for it. It came
  in ACP 127 form, plain or framed, it was received for this station (`mine`:
  not overheard, not heard garbled, not an unverified modem decode), and
  `receipt_id` is "". The route may still refuse the receipt (a crossing). A
  screen offers K on a row with `takes_receipt`. The row is the
  message's own: its `id` is the frame's id (PNA1) or `PLAIN-...`, never the
  `DEC-...` row of the same burst.

### list with dir

`{"cmd":"list","dir":"in","mine":false,"hide_delivered":false,"include_processed":false,"limit":50,"after_id":"..."}`
→ `{"ok":true,"dir":"in","messages":[rows],"more":true,"last_id":"..."}`

Newest first. `include_processed` also shows processed and discarded ones.
`hide_delivered` applies to confirmed addressee delivery.
Pass `last_id` as `after_id` for the next page. `dir:"out"` lists sent
messages the same way. `list` without `dir` is the plain call above.

### get: MSG-VIEW

`get` adds `inbox` (one row), `events` (the message's own log, oldest
first: `seq`, `ts`, `text`), `props` (`precedence`, `compress`, `encrypt`,
`key` (the indicator, never key material), `source`, `destination`, `ale`,
`data_rate`, `interleave`, `checksum` (`pass`/`fail`/`none`, the MSC
digest) and `props_note`), `reception` (below), `decoded` (the clear
text of a message in our cipher when this station holds the key, else empty,
with `decoded_note` "No key for this message on this station.") and
`corrected_text`. `{"read":"Y"}` marks it read (MSG-VIEW opening it).

`data_rate` and `interleave` come from the row's `reception` block:
`data_rate` is its `rate_bps` as `"600 bps"`, and `interleave` is `"short"`
for `S`, `"long"` for `L`, `"ultra short"` for `U` and `"medium"` for `M`.
Each is `""` when the block does not give it and on a row with no block
(a message this station sent, or one typed in).
`props_note` says which: "from the station controller's report of this
burst", "from the capture's listing", "the station controller gave no
report of this burst", or, with no block, "the station controller does not
report data rate or interleave for this row".

### heard: a modem decode's list row

A `list`, `search` and `get` row of a modem decode (`unverified` true) carries
`heard`, so a screen can name the decode without a `get` per row. Other rows
carry no `heard`.

```
"heard":{"waveform":"110A","mode":"600S","channel":"<LABEL>","radio":"<radio table name>","bytes":23,"text":false}
```

`waveform`, `mode`, `channel` and `radio` are those of the row's `reception`
block ("" when it has none; `channel` is a table label, never a dial).
`bytes` is the burst's size in bytes (the escaped `body` is longer). `text` is
true when every byte is printable ASCII or a line feed, tab or carriage return.

### reception: how a received burst was heard (Data link, Network management)

`get` on a row read from a received burst adds `reception`. The `DEC-` row
carries it, and so does each `PLAIN-`, chat or frame row read from the same
bytes. It is `null` on every other row. `list` rows carry no details, so
they carry no block. **There is no frequency in any field.** `channel` is a
table label or null, never a dial.

```
"reception":{"report":"controller"|"capture"|"none","why":"…"?,"service":"S"|null,
  "channel":"<LABEL>"|null,"radio":"<radio table name>"|null,"waveform":"110A"|"110D"|…,
  "mode":"600S"|"D13M"|…|null,"rate_bps":600|null,"interleave":"U"|"S"|"M"|"L"|null,
  "quality_db":X|null,"quality_note":"…"?,"start_utc":"…Z"|null,"end_utc":"…Z"|null}
```

| Field | Unit and meaning |
|---|---|
| `report` | Where the block came from: `controller` (gale-rx's `status.heard`), `capture` (the capture's listing), or `none` (no report). |
| `why` | Present only when `report` is `none`, and says why. |
| `service` | The service the burst was heard in. For SIS this is the socket's service. For a capture it is the one Services, "Received traffic", gives: the sidecar's `service`, else the service of the plan channel the sidecar's `label` names. It is null when the burst has no service, as when a capture's sidecar names neither. |
| `channel` | The channel table's label, or null. Never a dial: a value that reads as a frequency is null. |
| `radio` | The radio table's name for the receiver, or null. |
| `waveform` | The reported waveform, for example `110A` or `110D`. With no controller waveform it is `"110A (assumed)"` for SIS. |
| `mode` | The modem's mode name, for example `600S`, `1200H`, `2400V` or `D13M`, or null. |
| `rate_bps` | The data rate in bits per second, or null. |
| `interleave` | `U` (ultra short), `S` (short), `M` (medium), `L` (long), or null. |
| `quality_db` | The modem's quality figure in dB, or null. It is a number only when the report or listing gives one as a number. The core never reads it from free text. |
| `quality_note` | Present when `quality_db` is null: "the modem does not report quality". |
| `start_utc`, `end_utc` | ISO 8601 UTC with milliseconds, or null. |

For 110D, a mode of `D<wid><il>` supplies the interleaver when the report
omits it. The WID is 0 through 13. The data rate comes from the report or
listing and is null when it is missing. For 110A H and V modes, the digits
supply the rate when the report or listing omits it.

**Sources.**

- **`controller`.** These fields come from the entry in gale-rx's `status`
  reply on the controller socket (greybeard-ale `docs/station-controller.md`)
  that matched the indication:
  `"heard":[{"seq","boot","sha256","bytes","service","channel","radio","waveform","mode","rate_bps","interleave","quality_db","carrier_utc","last_data_utc","no_carrier_utc","time_basis","delivered"}, …]`.
  The list holds the last 20 entries, newest first. `start_utc` is
  `carrier_utc`. `end_utc` is `no_carrier_utc`, else `last_data_utc`.
- **`capture`.** These fields come from the capture's listing entry and its
  sidecar, as the core reads decodes from the scanner's capture folders.
  `mode`, `rate_bps`, `interleave` and `quality_db` are the entry's own
  fields. With no `rate_bps` or `interleave`, the two are read from a `mode`
  of digits and `S` or `L` (`600S`). `start_utc` is the capture's start plus
  the entry's `start_s`, and `end_utc` is the start plus `end_s`. The
  capture's start is the sidecar's `start_utc` or `utc_start_unix`, else the
  capture name's leading `YYYYMMDDTHHMMSSZ`. `radio` is the sidecar's or the
  listing's `radio`, else the one receive-only radio the controller's status
  names for the scanner, when it names exactly one. `channel` is the
  sidecar's `label`. Both paths give a block of one shape.
- **`none`.** `service` is the socket's, `waveform` is `"110A (assumed)"`,
  and every other field is null. `why` reads "the controller's status named
  no burst with this sha256 on S" when status answered, or "the
  controller's status did not answer" when it did not. Until the second
  read, `why` reads "no report yet: the controller's status is read at once
  and again 2 s later".

**The match.** The key is the socket's service plus the full sha256 of the
U_PDU.

- Per service, the k-th indication pairs with the k-th entry that has
  `delivered` above 0, in that service, in gale-rx's current `boot`, and with
  a `seq` above the last one taken in that boot. Pairing goes in `seq`
  order, oldest first.
- The sha256 must match as a check. So two different bursts close together
  are told apart by sha256. An entry that does not match is passed over. An
  indication the core dropped (a SAP its connection did not bind) leaves
  its entry untaken, and an entry passed over that way is logged.
- The same bytes twice are taken in order. They make one `DEC-` row, which
  keeps the first report as its block. The second report is appended to that
  row's events. A block of `none` is replaced by a later report.
- At core start, the newest `seq` already delivered in each service is the
  floor, so an older entry is never taken. When an indication is already
  waiting at that first read, the floor sits below that many newest entries.
  A new `boot` (gale-rx restarted) resets every floor to 0.
- An entry under the indication's sha256 whose service is not the socket's
  is refused and logged, and is never taken.
- The core never parses a free-text log line for any of this.

**Timing.** The row comes first. The core stores the `DEC-` row (and the
rows read from it) at once and never holds traffic back for a report.
After an indication, the core reads `status` once right away and once more
2 s later, on the controller caller's own thread. It never reads on the SIS
link's thread, and it never waits on the socket while it holds the core's
lock. gale-rx writes the entry before its S_UNIDATA_INDICATION and sets
`delivered` after it, so the second read finds it. If nothing has matched
after the second read, the block says `none`.

**Stored.** The block is kept in the `reception` table, keyed by message id,
with the burst's sha256, so it survives a restart. Purging a row removes
its block.

**Basis and departures.** The core is the networking controller and gale-rx
is the link controller (141B D.4.2.8 [5]). D.4.2.8.3 says: "Received
messages delivered by link controllers to an HFNC shall be accompanied by
the link layer address of the sender of the message." That sentence names
only the sender's link-layer address. The block goes beyond it, under the
paragraph's opening statement that "the specifics of this interface are not
yet fully standardized" (D.4.2.8). Our block travels beside the message, as
a report about that one burst. It is not a D.4.2.8.2 link-quality report,
because D.4.2.8.2 says such reports "shall not contain data such as channel
numbers that are relevant only to the link controller", and this block
carries the channel's label. The times are upper bounds until plan D5
(stage 4), because the modem gives no sample position for a live burst.
`time_basis` (`rtcp`) is gale-rx's and is not passed on.

### pending, mark, mark_all

- `{"cmd":"pending","all":false,"limit":200}` →
  `{"pending_count","errors_count","last_processed","pending":[rows],"errors":[{"record","id","dtg","from","raw","errors":[...]}]}`.
  Pending: received for this station, not processed or discarded (`all`
  adds overheard traffic). Errors: heard damaged, not discarded.
- `{"cmd":"mark","id","state"}`: `processed`, `discarded`, `reviewed` (read)
  or `new` (clears all three). Returns the new `state`. Messages this
  station sent are refused.
- `{"cmd":"mark_all","list":"pending|errors","state"}`: `state` is
  `processed` or `discarded` (default: processed for pending, discarded for
  errors). Returns `marked` and `ids`, the ids it marked.
- `{"cmd":"reply_draft","id"}`: a reply to a message received, filled in
  for MSG-COMPOSE. Nothing is sent or stored. Returns `template` (GENADMIN
  for ACP 127 traffic, FREE_FORM for chat and anything else), `procedure`
  (the one the message came in, when the template takes it; empty for the
  template's own), `to` (the original FM line, else the sender's call),
  `to_station` (the call to send to over the air), `subject` (the
  original's SUBJ line, as it was; empty when it had none), `prec` (the
  original's), `values` (the same, by compose field key: `to`, `to_station`,
  `prec`, `subj`, and `routing` for ACP 127 plaindress) and `in_reply_to`
  (`id`, `from`, `subject`, `serial`). Pass `values` to `compose_check`
  and `compose_send` as the form's starting values.
  If the service refuses the reply procedure, the draft falls back to `PLAIN`.
  If the service also refuses `PLAIN`, the call returns the original refusal.

### qsl, tag, correct, export

- `{"cmd":"qsl","id","send":"N"}` marks it QSL by this station. With
  `send=Y` it marks it and queues MSC's receipt line to the originator, for
  any message received in ACP 127 form, plain or framed (PNA1). Returns
  `marked`, `sent`, `out_id`, `frame_ack`, `frame_ack_reason`, and `emcon`
  when EMCON holds it. `marked` is true when the call marked it: on
  `send=N`, and on `send=Y` when the receipt is queued.
- The receipt and the frame ACK are different things in different layers,
  and neither waits on the other. The frame ACK is Data link: the link's
  automatic answer that a frame came in whole. The receipt is Transport: the
  operator's answer that the receiving station has the message. The data
  link carries a message's blocks in order but cannot guarantee delivery,
  and the layer above it deals with that [5, para. D.5.2.5]. ACP 201 says an
  acknowledgement "should not be confused with a reply or receipt" [3, para.
  320], and that automatic receipts "cannot be relied upon" to show the
  addressee has read a message [3, para. 222]. The core reads a frame ACK the
  same way, as an automatic answer that proves nothing to the originator. So
  a framed message takes the operator's receipt whether or not its ACK went,
  and `frame_ack` only reports it. ACP 127(G) names receipts only as the
  station-to-station receipts given for FLASH traffic [1, para. 151.b], and
  says nothing of link-level acknowledgement.
- With `send=Y` on a message that takes no receipt, the call changes
  nothing: it answers `"ok":true,"marked":false,"sent":false`, with
  `not_sent` saying why. A receipt is only for a message received for this
  station (`mine`), so the row's state is checked first:
  - "an unverified modem decode takes no receipt; K the message the core
    read from it": a `DEC-...` row, checked by nobody. The frame or plain
    row read from the same burst takes the receipt.
  - "it was heard garbled; ask for a repeat, and K the good copy": a garbled
    copy is answered with a request for retransmission, not a receipt
    [1, para. 419.a].
  - "it was not addressed to this station (overheard); no receipt is ours
    to send": traffic for another station. Receipts are given station to
    station [1, para. 151.b], and the stations that answer a message are its
    addressees: action addressees reply to the originator, and information
    addressees "are not to send an acknowledgment unless otherwise
    directed" [3, paras. 223-224]. Reading, not the publications' words: a
    station that overheard a message is neither, so the receipt is the
    addressee's to send, not ours.
  - "only ACP 127 traffic takes a QSL receipt": its text is not in ACP 127
    form.
  - "a receipt for it was already sent: `<id>` is `<state>`": a receipt
    `qsl` queued for it is still live, `queued`, `sending`, `written`,
    `held`, `sent`, `unacked` or `acked`. The answer gives that receipt's
    id as `receipt_id`. A receipt `cancelled` (its y answered n, expired or
    closed, or the operator's `cancel`), `failed` or `expired` does not
    count, so K may be pressed again and queues a new one.
  The message is not marked QSL, and a mark set before stays. `send=N` marks
  it, on any row received, overheard and garbled ones too: the mark is this
  station's own record and sends nothing.
- "Already" is read from the station's database, not from memory, so it
  holds across a restart: `inbox_receipts` keeps each receipt's id with the
  received message it is for, and the receipt's state is its row in
  `messages`. It is per row. The core records no link between a `DEC-...`
  row and the row read from it, which is why the decode takes no receipt.
- `frame_ack`, on the answer and on the in-box row, is what became of the
  latest automatic ACK of the frame that brought the message. The core keeps
  it in `frame_acks`, one row per frame received, updated as the ACK goes.
  The message's log keeps every step.
  - `sent`: it went on the air (the modem finished sending it, or the
    station controller keyed it).
  - `pending`: queued for the air, or written to the outbox for the
    controller to key.
  - `refused`: it never went. `frame_ack_reason` gives the core's reason as
    the log says it, for example "the amateur service's table allows no
    automatic ACKs or answers".
  - `failed`: it was tried and did not go, or the controller does not say
    whether it was keyed. `frame_ack_reason` says which.
  - `none`: framed, with no ACK sent: a broadcast, traffic overheard or
    heard garbled, a station with ACKs off, or a message stored before the
    core kept this record. `frame_ack_reason` says which, when the core
    recorded it, else "".
  - `not framed`: it did not come in a frame. It is plain traffic
    (`PLAIN-...`), a chat line (`CHAT-...`) or a modem decode (`DEC-...`).
- The receipt waits written for the operator's y like any send. When its y
  is answered n (`key_cancel`), expires unanswered, or its connection
  closes, the receipt is `cancelled` and never keyed, and the QSL mark this
  call set is cleared: the message is not marked QSL. A QSL mark set before
  this call stays. On the y the receipt is keyed and the mark stays, as
  before. When the receipt is refused (a crossing, or any other reason the
  core gives), the call fails and the QSL state is as it was before the call:
  not marked if it was not, the earlier mark if it was.
- `{"cmd":"tag","id","text"}`: one line, 80 characters at most, no
  frequency. Empty clears it.
- `{"cmd":"correct","id","body"}` keeps a corrected copy beside the
  original (`E` in MSG-VIEW). Empty removes it. `retransmit` and `export`
  use it.
- `{"cmd":"export","id"}` writes the message as received (an enciphered one
  stays enciphered) to `<station folder>/export/<id>.txt`, and the corrected
  copy to `<id>.corrected.txt`. Returns `folder` and `files`.

### retransmit (T in MSG-VIEW)

`{"cmd":"retransmit","id","to","ale"?,"de"?,"key"?,"compress"?,"lines"?,"prec"?,"route"?,"confirm":"Y"}`
→ `{"ok":true,"out_id","to","key","route","route_note","emcon"?,"compress"?}`

Refused without `confirm=Y`: the screen sends it only after the operator's
`y` on the confirm panel. Goes to `ale` if given, else `to`. `de` must be
this station's call, its address in the message's service, or empty (it sends
as that address). `lines` picks lines of the
message (`3-5,9`), not of an enciphered one. `key` (an indicator or a net
name) enciphers in our cipher slot; the message needs a DTG line. `compress`
is noted and sent uncompressed (no compression yet). `route` is written to
the log; everything goes out the station's one transmit route (`route` in
the reply) until transmit is unlocked.

### search (MSG-SEARCH)

`{"cmd":"search","sender","serial","dtg","recipient","types":"SITREP,...","filters":"delivered,unprocessed,processed,discarded","expr","limit":200}`
→ `{"ok":true,"filter":"<effective filter, for line 22>","more":false,"messages":[rows]}`

Case-blind. `sender`, `recipient` and `dtg` match anywhere; `serial` is the
whole value; `%` is a wildcard in all four. `filters` are OR'd; with none,
discarded messages are left out. The `delivered` filter selects confirmed
addressee delivery. `expr` is the advanced line:
`field op value` joined by `AND`, `OR`, `NOT` and parentheses. Fields:
`from, to, serial, dtg, type, prec, state, tag, id, key, text`. Ops: `=`
(whole value, `%` wildcards), `!=`, `~` (contains). Quote values with
spaces: `text ~ "ALL QUIET"`. The core reads it into its own tree; nothing
of it reaches SQLite. A bad expression is refused with the character where
it went wrong.

### log streams and activity counters (MSG-ACTIVITY)

`{"cmd":"log","stream":"io|app|msg","after":0,"limit":100,"q":"..."}` →
`{"ok":true,"stream","events":[{"seq","ts","id","text","dir"?,"route"?}],"last"}`

- `io`: traffic in and out (`dir` `in`/`out`; `route` on `out`), and BBS
  answers and machine commands.
- `app`: the core's own lines (no message id).
- `msg`: lines about messages. With `q`, those whose message id, sender,
  serial or tag match, or whose text has `q` (the EVENTS tab search).

Poll with the reply's `last` as `after`. `log` without `stream` is the
plain call above.

`{"cmd":"activity_counters"}` →
`{"ok":true,"session_since","watched_routes","routing","stored","received_session","processed_session","duplicates_session","purged_session"}`.
The session starts when the core last started. `watched_routes` counts the
routing rules. `purged_session` counts what `purge` deleted since then.

### purge (BBS-SETUP: purge processed/discarded after N days)

`{"cmd":"purge","dry_run":"Y","days":30,"limit":200}` →
`{"ok":true,"dry_run":true,"days":30,"count","in","out","purged","kept":{"pending","owed_qsl","routing_due","on_qru","part_resend"},"items":[{"id","direction","state","age_days"}]}`

A dry run unless `dry_run` is `N`: the screen shows `count` first, then
asks (default No). `days` defaults to the BBS setting `purge_days`. It runs
only when called; nothing is purged by itself.

- In box: messages marked processed or discarded more than `days` ago.
- Out box: acked, cancelled, failed or expired, last changed more than
  `days` ago.
- Never: anything not yet processed or discarded (`pending`), a sent
  message still waiting for its ack or QSL, a processed message that still
  takes a receipt (`takes_receipt`, plain or framed) and that this station
  hasn't QSL'd (`owed_qsl`), routed traffic not yet sent
  (`routing_due`), a message on a QRU list just given (`on_qru`), a sent part
  a resend may need (`part_resend`). `kept` counts the old ones held back,
  by reason.

The message and its plain copy go; its event lines stay. One log line says
how many went.

### report (MSG-REPORTS)

`{"cmd":"report","kind":"station_log|comtrafstat|comtrafsum","from":"YYYY-MM-DD","to":"YYYY-MM-DD","lines_per_page":60}`
→ `{"ok":true,"kind","from","to","lines","text","pages":[...],"draft"?}`

UTC days, both included; default today. Lines are 69 characters or fewer.
- `station_log`: the station log's entries and every message in and out,
  by time.
- `comtrafstat`: the status now (the dates aren't used): pending action,
  outgoing link status (queued, sending, held, written and not keyed yet,
  sent, failed, expired), the count of formatting errors.
- `comtrafsum`: counts for the period by precedence, received and sent,
  link acknowledged, failed or expired, overheard, errors, processed and discarded.
  SENT counts a message that went on the air: one with a send recorded, or
  sent or acknowledged. One written to the outbox and not keyed yet, queued or
  held is not sent.
  `draft` (`template` FREE_FORM, `prec`, `subject`, `text`) opens in
  MSG-COMPOSE; nothing is sent from here.

`{"cmd":"report_export","kind":...,"from":...,"to":...}` (the same fields as
`report`) writes that report's `text` to the station's export folder, beside the
database, as `KIND-FROM-TO.txt` (gale-term's name; an earlier file of the same
name is replaced), and returns `{"ok":true,"kind","from","to","folder","file","bytes"}`.
It is MSG-REPORTS `e`. A bad kind or day gets `report`'s own error and writes
nothing. In training it writes to the practice station's folder, as `export` does.

## Transmit: written, then sent

The core never keys the radio. With the station controller it doesn't build the burst either. It
writes each message as its frame and marks it `written`. After the operator's y, or under a
standing mode the core holds, it hands the frame down unopened over STANAG 5066 SIS (next
section). The controller builds the 110A burst, orders gale-key, and answers the frame on SIS.
That answer is the result:

- `S_UNIDATA_REQUEST_CONFIRM` confirms ARQ delivery to the far SIS client
  (STANAG 5066 Edition 3 Annex A §A.2.1.7, Figure A-43(a)). A matching
  confirmation changes the message to `delivered`. An operator QSL receipt
  is recorded separately.
- The local non-ARQ transmission result is `S_MANAGEMENT_MSG_INDICATION`,
  message type 1, with the complete U_PDU as its body on the bound socket
  (Annex A §A.2.2.19, Figure A-19). This changes the message to `sent` and
  starts the Transport ACK clock when applicable. It carries no delivery evidence.
- `S_UNIDATA_REQUEST_REJECTED`: not keyed. The message becomes `failed`, shown to the operator as
  "not keyed: why". `why` is the controller's sentence, read from its `status.last` under the
  frame's sha256, because SIS carries only a reason code.
- No answer within the time to live plus 270 s, or a dropped connection, is not a failure by
  itself: the frame may have been keyed. The message is settled from `status.last` (below). The
  270 s are the controller's `claim-max-s` (120 s) plus its order timeout (150 s): the time to
  live bounds only the wait before the key starts, and the answer comes after the key.
- A result for an ack or orderwire is logged only.
- `status` counts `written`.
- **The outbox file goes with a final result.** The core writes each frame to its outbox as
  `BURST.frame` (`BURST.wav` on `link = burst`), and nothing else removes it: the controller
  takes the bytes over SIS and removes only its own burst files, and gale-key only its own
  48 kHz copy. A confirm or a reject (or `BURST.key.json` keyed or refused, or a refusal at
  gale-key's accept) is final for that burst, so the core removes its file then, whatever
  state the message is in now. A requeue writes a new one. A result that is unknown keeps the
  file, because a late answer, or the settling below after a restart, reads the frame's
  sha256 from it. A burst the core holds no row or answer for is left alone.

**A frame nobody is waiting on.** A message `written` and handed down when the core stops has
no one waiting for its SIS answer. Nor has one whose answer did not come in time, or whose
connection dropped. At start, at the deadline and at the drop, the core settles each such
message from the controller's `status.last`, under the frame's sha256:

- `result` `keyed`, or `delivered` (the controller’s ARQ link transfer result): `sent`, and the ack clock
  starts, as for a confirm.
- `result` `refused`: `failed`, "not keyed: why", with the controller's `why`.
- `result` `unknown` (gale-key has the order): the message waits, still `written`.
- Not in `status.last`, or the frame is gone from the outbox: `failed`, with the error
  "result unknown: check the log before resending". It may have been keyed, so it is never
  called "not keyed", and the core sends nothing again by itself.

A request that ran out of time may still be answered. The core keeps it on its connection's
late list (up to 16, for 300 s), and matches every answer against that list first, oldest
first, before the requests still waiting. So a late answer is never taken for a resend of the
same bytes. It settles its own message: one still waiting on `status`, or one failed as "result
unknown", takes the answer's result. A message sent again meanwhile is left to its own answer.
A dropped connection empties the list.

`status` is read at start, again each time a SIS connection binds, and every 2 s while a message
waits. While `status` does not answer, the message waits. A wait ends after 270 s (the
controller's `claim-max-s`, 120 s, plus its order timeout, 150 s) as "result unknown". Nothing is
handed down a second time by any of this.

`link = burst`, with no controller, is unchanged: practice, test stands, and
`tools/stub_channel.py --key-results`. The core runs gale-tx into the outbox and reads
`BURST.key.json` beside each WAV.
For greybeard-ale #231 tests only, `tx-level-dbfs` (or `--tx-level-dbfs`) sets the gale-tx peak
from -60 to 0 dBFS. Leave it unset for gale-tx's default. No design decision has been made.

*Until 2026-11-27 (D11) the core built every burst itself and learnt the result only from
`BURST.key.json`. That text was then replaced by a version that also sent a control part on the
controller's socket. Both are superseded by lean SIS. The old text is in this file's git
history.*

## Keying: the core asks the station controller

greybeard-ale's station controller (gale-rx grown, greybeard-ale `docs/station-controller.md`)
is the link controller for the station's radios. The core is the networking controller. The
interface between them is 141B D.4.2.8. **SIS is its only link** (decision D11, "lean SIS now",
greybeard-ale #18): STANAG 5066 Annex A, with no field added. The core never talks to gale-key
and never keys the radio. There is no VOX. Only a station on the greybeard modem has a
controller. Training refuses every call here. No channel number and no frequency cross.

This is the core's 5066 client (docs/stanag-5066-client.md) with `link = controller`
(`--link controller`, with `--captures` and `--controller-socket`). Its primitives are STANAG
5066 Annex A v1.2 (A.2.1, A.2.2), held in `msc-handoff/standards/stanag-5066/`:

- **Where.** One Unix socket per service, `--controller-sis-dir` (default `/run/gale-rx`) plus
  `sis-<service>.sock`. The core sends each message on its service's socket, and that is how the
  controller knows the service. The controller accepts only the core's systemd unit, by its peer
  check. SIS framing is unchanged; only the transport is local, because a TCP peer has no
  `SO_PEERCRED`. The core's 5066 client gains this socket-path setting.
- **Two SAPs, with their Annex F meaning.** A SAP names the client application. Annex F v1.2
  Table F-1 leaves 12 to 15 "available for arbitrary use" (10 and 11 are reserved), and the
  core's frames are none of its assigned protocols. *Until 2026-11-27 this line quoted Table F-1
  through the Wireshark dissector as leaving 13 to 15. Corrected from Annex F itself; 13 and 14
  are in either range.* On each service's socket the operator's sender binds
  SAP 13, and the automatic sender (routing, machine answers, ACKs, orderwires) binds SAP 14 where
  the service's table allows any automatic mode the core sends (`automatic_modes`, any mode but
  `ale`: the controller makes the ALE answer, and the core sends nothing under it). The controller treats SAP 14 as
  control automatic. Each sender has its own connection, bound with S_BIND_REQUEST: non-ARQ,
  no delivery confirmation, in order, no retransmission (A.2.2.3, Figure A-3). A dropped
  connection binds again every 3 s.
- **One frame per request,** non-ARQ, with no delivery confirmation asked, to the all-stations
  address as a group address (A.2.2.28.1). The time to live goes in 2 s units (Figure A-20); 0
  is no limit, and the answer is then waited for until it comes or the connection drops. Stage 1 makes no link, and the frame's
  header names the addressee, as on every path. Priority comes from the precedence, as in that
  document, and the time to live is `s5066-ttl` (600 s).
- **ARQ on the ALE link.** The optional `transport` field is accepted by
  `send`, `compose_check` and `compose_send`. `arq` requires ARQ for this message,
  and `non-arq` requests the local transmission service. If omitted, the
  existing selection uses ARQ while `status.linked` offers it for the recipient
  and service. An explicit selection is kept with the message through keying.
  An ARQ request uses ARQ (0001), client delivery confirmation (10), and
  in-order delivery (Annex A Figure A-29). The controller resolves the remote
  5066 node from the active ALE link, and checks the intended peer against that
  link at submission. A missing or different link rejects the ARQ request.
  Non-ARQ uses no delivery confirmation.
- **At most the bound MTU.** The MTU comes from S_BIND_ACCEPTED on the message's service
  socket: Annex A A.2.1.3 (7) says 2048 bytes for a general-purpose node, but the controller
  may give a different value. The core never cuts a frame into pieces on this link, because
  the controller would have to open the message to join them. A message whose frame is over
  the bound MTU is refused before the y: "too long for one burst: N bytes, the station
  controller takes M". Tapes and bundles go as parts of up to 6000 bytes (Parts of long tapes
  and bundles), so a part over the bound MTU is refused the same way.
- **One answer per request,** a broadcast included: a confirm or a reject. Annex A issues these
  only when confirmation was asked (A.2.1.7 (2)); the controller departs and answers every request.
  The answer carries the U_PDU's first bytes, which name the request it answers (A.2.1.7 (7)).
  S_KEEP_ALIVE is answered in kind.
- **Received traffic comes up as S_UNIDATA_INDICATION** (A.2.1.9, A.2.2.21) on each service's
  socket. The station controller, gale-rx, delivers each decoded bare 110A burst as one
  indication, with the burst's bytes as its U_PDU. A bare burst carries no 5066 header, so the
  controller fills the indication's fields by convention. This is a departure from Annex A,
  noted on our side:
  - destination SAP 13, the operator's bound SAP (SAP 14 on a connection bound to 14);
  - destination address the all-stations address, 0x0FFFFFFF;
  - source address 0, meaning unknown;
  - transmission mode non-ARQ (0010, Figure A-30).

  The indication's service is the service of the socket it arrived on, never a dial. The core
  reads the burst as it reads a decode from the captures. It makes an UNVERIFIED `DEC-` row of
  the whole burst, then reads the messages its bytes hold, so ACP 127 plain traffic makes its
  own `PLAIN-` row. The `DEC-` row's source names the live stream,
  `SIS sis-<service>.sock SAP <n>`. The core reads neither the source
  SAP nor the source address. A connection reads only an indication for the SAP it bound
  (A.2.1.9 (3)): one for any other SAP, 14 on a SAP 13 connection included, is logged and
  dropped. So is a malformed one. In both cases the connection stays up and stays bound. Row ids
  come from the bytes, so a burst that arrives both over SIS and in a captures listing makes one
  row of each kind. How the burst was heard (channel label, radio, waveform, mode, data rate,
  interleave, times) comes afterwards from gale-rx's `status.heard` and goes into the row's `reception`
  block (In box, "reception").
- **The captures stay alongside it,** for nets and for debugging: the modems' captures are read
  as `link = burst` reads them, into the same rows.
- **Settings that leave.** `tx-mode` and `tx-cmd` leave the core for this link, because the
  controller runs gale-tx. The core writes each frame whole to the outbox as `BURST.frame`, and
  reads no `BURST.key.json`. On the local socket it sends no `key`, no `cancel` and no `prepare`
  for a send.

The three parts of D.4.2.8:

1. **Link control** (D.4.2.8.1). The controller claims the radio for each message itself. The
   core asks for a link only on the operator's ALE call: one `claim` with `to`, after his y (see
   ALE calls).
2. **Link quality reporting** (D.4.2.8.2). Reports per station feed the core's stations heard,
   and they name no channel. Today they come from the scanner, and stage 1 adds none.
3. **Network messages** (D.4.2.8.3). The frame goes over SIS. The service is its SAP, and the
   controller chooses the channel.

**The core reads the controller's `status`** on its local socket, `--controller-socket` (default
`/run/gale-rx/control.sock`), for the y question and `key_status`. The other requests it
sends there are `grant` and `revoke`, for the standing modes, `channels` and `channels_reload`
(the channel table of record), the steps (`steps`, `step_prepare`, `step`, `step_cancel`;
see Steps), and the operator's ALE call (`claim` with `to`, and `release`; see ALE calls).

A frame is handed down only when all of these hold. Otherwise the call is refused with the
reason, or, for an automatic send, the reason is logged once:

- it is a message of ours, still `written`, not handed down yet;
- the route function gives it a route: the message's and the destination's services are one (see
  Services);
- the controller's `status` names a channel for its service (`send_channel`);
- its frame is at most 2048 bytes;
- EMCON is off.

The controller tells the tuner daemon the channel as part of its sequence. The core is no longer
in that path.

### ACK and orderwire bursts

An ACK or an orderwire written to the outbox is not a message: the core keeps
it in memory only, until its result comes. It is keyed under the standing mode
`machine`, once, on the core's own thread, as an automatic send is:

- its service is that of the message it answers, else that of the station it
  goes to in the book. With neither, it is never keyed. It goes through
  the route function like every send. It is keyed only where its service's
  table allows it, and the station's own service's too (see Services);
- its channel is the one the core was on when it was written. With the
  controller, the controller chooses it, and it goes on SAP 14;
- with no `machine` grant it stays unkeyed, in the outbox or, with the
  controller, held in the core and not handed down, and `status` counts it in
  `keying.answers_written`;
- its result is logged only (see "Transmit: written, then sent").

### key_prepare, key_confirm, key_cancel: the operator's y

`{"cmd":"key_prepare","msg_id":"ID"}` (or `"burst":"BURST.wav"`), sent when
the kiosk opens its y dialog →

    {"ok":true,"prepare_id":"KP-0123456789abcdef","expires_s":120,
     "confirm":{"kind":"air","service":"S","channel":"<LABEL>","control":"local","id":false,"ptt":"rts",
                "msg_id":"ID","burst":"BURST.wav"}}

A prepare is only for a burst already written: `msg_id` or `burst` must name
a message of ours in state `written` whose `BURST.wav` is in the outbox now.
An empty call, an unknown message or burst, a message in any other state, or
a burst whose WAV is gone is refused, and the controller isn't asked. gale-key binds
its token to the WAV's bytes, so a prepare never covers a burst written later.

The core asks the controller to prepare. The controller runs the service
table's checks and has gale-key run every gate, and it answers with gale-key's
one-shot token. The core holds the token against `prepare_id`. The token
never leaves the core: not in a reply, not in the log. `confirm` is gale-key's
summary for the y, and only the fields the kiosk shows: `kind`, `service`,
`channel` (the label), `control`, `id` (whether the ID goes out), `ptt`. No
frequency goes to the kiosk: any text from gale-key that names one is
replaced by "(gale-key's text named a frequency; not shown)". The same rule
holds for every text the core passes on from gale-key, the controller or the
scanner (reasons, status texts, log lines). An ISO 8601 date-time in that text
("2026-11-29T16:52:07.123Z", with or without a fraction, with Z or an offset)
is not a frequency: it is shown as given, and a frequency beside it still
hides the text. A message's own text is held to the stricter rule of
`compose`: a time with a fraction there is still refused. A refused
prepare holds nothing and returns gale-key's reason. A new `key_prepare` for
the same burst drops the token held before it.

The held token is bound to that exact burst: the WAV's path and sha256 (read
when the prepare is made), the message's service and the channel. It belongs to
the connection (API socket or gale-web's WebSocket) that opened the dialog: it
is confirmed only there, and dropped when that connection closes (a page
reloaded with the dialog open). One never confirmed or cancelled is dropped at
`expires_s` (gale-key's 120 s), whether or not anything asks for it again.

`{"cmd":"key_confirm","prepare_id":"KP-...","confirm":"Y"}`, sent on the
keyboard y →

    {"ok":true,"kind":"air","msg_id":"ID","burst":"BURST.wav","asked":true,
     "controller":{"reached":true,"answered":true,"ok":true,"accepted":true,"reason":""},
     "note":"the message stays written until BURST.key.json says keyed (sent) or refused (failed)"}

The core marks the burst asked and sends the controller `key` with the token.
`controller` is the controller's reply, frequency-free; `accepted` says it
took custody of the burst. For one release the same object is also given as
`gale_key`. The message
stays `written` until the result file comes. The call is refused, and nothing
is sent:

- without `confirm` of `Y` (the core never makes up a Y; the dialog stays held);
- sooner than 0.5 s after the prepare (gale-key would refuse it; still held);
- after `key_cancel`, after the token was used, once it is past `expires_s`
  (gale-key's 120 s at most), or after its connection closed: open the dialog
  again;
- on another connection than the one that opened it;
- when the WAV is no longer in the outbox, or its sha256 differs from the
  prepare's;
- when the message is no longer `written` with that burst, its service or
  channel changed, the controller already accepted it, or the checks above
  no longer hold.

When the controller can't be reached, nothing keys: the call says why, the burst
stays `written` and may be prepared again.

`{"cmd":"key_cancel","prepare_id":"KP-..."}` → `{"ok":true,"prepare_id":"KP-...","dropped":true}`
drops a held token (`dropped` false when none was held). Send it when the
operator answers No or leaves the dialog. Nothing is sent, and the n undoes
what came before the y: a `qsl` receipt is cancelled and the QSL mark its
`qsl` set is cleared, and a message that `release` or `requeue` took from
`held` is held again. A dialog that expires unanswered, or whose connection
closes, undoes the same on the core's next pass (every 100 ms). A newer
`key_prepare` of the same burst is not an n: it undoes nothing.

**Who may send confirm.** The core has no client check of its own on
`confirm=Y`, here or on `retransmit`, `settings_set` and `tuner_tune`. That is
decided, not left out. Every port the core opens, the API port, the web
port's WebSocket and the first-start port, binds 127.0.0.1 only, so nothing on
the LAN can reach it. The web port also answers only a `Host` of this box's
own names, and its WebSocket only an `Origin` of this port, or no `Origin`
from a loopback peer. So only a process on the station itself can send a y,
and the station's threat model trusts software running as the station user.
The controller's local socket takes standing grants on the same terms. The
token still binds to its connection, its burst and its 120 s, so a second
client can't confirm a dialog another one opened. If any port ever binds
beyond loopback, this changes first.

**With the controller** (`link = controller`) there is no WAV and no gale-key
token. The y is the core's own:

- `key_prepare` reads the controller's `status` and answers with `confirm`:
  `service`, `channel` (the controller's `send_channel` for that service), and
  `id` (whether the service's table needs a station ID). A service with no
  channel in `send_channel` is refused with the controller's `why`. The core
  binds the prepare it holds to the frame's sha256, the service and that
  channel. It keeps the same connection rule and the same 120 s life.
- `key_confirm` with `Y` first reads `status.send_channel` again. If the
  channel differs from the one the y showed (the radio moved on its schedule),
  nothing is sent: the call answers `"asked":false` with the new channel, and
  the kiosk asks the y again. The answer holds the new dialog, and the old one is spent:
  `{"ok":true,"kind":"air","msg_id":"ID","asked":false,"channel_was":"<LABEL>","channel":"<LABEL>",
  "prepare_id":"KP-...","expires_s":120,"confirm":{...}}`. Otherwise it hands the frame down on SAP 13, the
  only thing sent. The frame is read once for the submit: those bytes are checked against the
  y's sha256, and those bytes are what goes down. Bytes of another sha256 are refused ("its sha256
  differs"), nothing is sent, and the message stays `written`. The window left is the milliseconds between that read and
  the frame's arrival, and the controller still checks the channel it keys on
  against the table. `status.last` names that channel, and the core shows it
  on the message. The `note` says the message stays `written` until the SIS
  answer: a confirm (`sent`) or a reject (`failed`).
- `key_cancel` drops the held prepare. Nothing was sent.

*Until 2026-11-27 (D11, "lean SIS now") this paragraph sent `prepare`, `key`
and `cancel` to the controller, naming the frame by its sha256. Superseded.
Later the same day, the service was briefly the bound SAP (the tables' `sap`
column). Superseded by one socket per service, so the SAP keeps its Annex F
meaning.*

### standing_prepare, standing_off: automatic sends

Routing, machine-mode answers and auto-QSL key under a standing grant per
mode, `machine`, `routing` or `auto_qsl`, each for one service. A mode goes on only through the same prepare and y,
sent through the controller. With `link = controller` the grant, revocation
and EMCON work exactly as below, through the controller's local `grant` and
`revoke`, and gale-key keeps its standing-grant gate. Each written frame of a
mode that is on goes down on SIS on its service's socket, SAP 14. Before
submitting the frame the core binds its exact standing mode to the
U_PDU digest using the controller's local submission metadata request.
The controller checks that service and mode before keying it as control
automatic (greybeard-ale `docs/station-controller.md`, part 3):

`{"cmd":"standing_prepare","mode":"routing","service":"S"}` →
`{"ok":true,"prepare_id":"KP-...","expires_s":120,"confirm":{"kind":"standing","mode":"routing","service":"S"}}`

`service` is required; none is never read as MARS. With the controller too, `prepare` kind
`standing:MODE` stays on the local socket, and `grant` carries its token.

then `key_confirm` with that `prepare_id` and `confirm` `Y` sends `grant` →
`{"ok":true,"kind":"standing","mode":"routing","service":"S","on":true,"controller":{...}}`.
It is refused under EMCON, and for a service whose table's `automatic_modes` does not
list the mode, or that is off on this station (see Services).
`key_cancel` drops it as for a send.

While a mode is on, each written burst of that mode is keyed with
`"standing":MODE`, once, on the core's own thread. When the controller can't be
reached, it is tried again 30 s later. An automatic send the operator
requeues or releases is his own from then on: no grant keys it, only his y.

`ale` is the fourth standing mode: answering an ALE call. A scanning station that is
called answers inside the reply window with no operator act (MIL-STD-188-141 Appendix A),
and in amateur service that answer is a key under automatic control. So it goes under a
standing grant the operator gives once with the y, for one service whose table lists `ale`
in `automatic_modes`. The core never keys `ale` itself: the station controller makes the
answer, and gale-key keys it under the grant. The core prepares, holds, reports and revokes
the grant exactly as for the other modes (EMCON, the table, the service on), and every
per-key gate (auto segments, EMCON, the caps, the radio read-back) stays gale-key's and the
controller's. The grant answers only an individual call to the station's own self-address,
never a group call or AllCall; the controller and gale-key enforce that, not the core.
No burst the core writes is marked `ale`, and `ale` alone opens no SAP 14
connection (Lean SIS link, "Two SAPs").

`ale_follow_on` grants the controller permission to answer a follow-on
channel proposal within an established AQC link. Its service must list
the mode. It uses the same prepare, confirmation, status and revoke
calls. ALE call answers retain their own `ale` grant. Like `ale`,
`ale_follow_on` never marks a core payload or opens SAP 14 by itself.

`{"cmd":"standing_off","mode":"routing"}` (`mode` is `machine`, `routing`, `auto_qsl`,
`ale`, `ale_follow_on` or `"all"`; no `service`: a mode is on for one service at a time) →
`{"ok":true,"mode":"routing","on":false,"gale_key":{...}}`. The mode is off in
the core at once, whatever gale-key answers, and gale-key is sent `revoke`.
EMCON turned on turns every mode off the same way. gale-key also revokes
grants itself (EMCON, the hourly cap). A burst
keyed under a grant gale-key no longer holds comes back refused, and the
message is `failed`; gale-key's reply turns that mode off in the core, so the
next bursts wait for the operator's y. gale-key has no exit code of its own
for this (it is exit 2, as every refusal is), so the core reads its wording:
a reason starting "no standing grant for MODE", for the mode it asked under. The core holds its modes in memory
only, as gale-key does: after a restart every mode is off until the operator
gives the y again.

#### Busy: asked again

While gale-key keys, the controller answers every request but `status` with
`busy: keyed` (greybeard-ale `tools/gale_key.py`). The core never drops a
standing request for that (#27). It asks again every 0.2 s:

- `standing_prepare`: for up to 3 s (inside the kiosk's 5 s reply wait). Still
  busy, it is refused with the controller's words, `busy: keyed`, and no
  token is held: the operator asks again once the key is down.
- `key_confirm` of a standing grant: for up to 3 s while the reply waits, then
  on the core's own thread. Still busy at 3 s, the reply is
  `{"ok":false,"pending":true,"kind":"standing","mode":M,"service":S,"error":"standing M not granted yet: busy: keyed: ..."}`.
  The grant is asked only while the y's token lasts (up to 1 s before its
  end), so a grant never outlives the y. It lands as `keying.standing` naming
  the mode; when the token runs out first, the grant fails in the log and in
  `keying.standing_failed`, and the operator's y turns it on again. A grant waits
  behind a revoke of its mode still being asked.
- `standing_off`, and EMCON's revoke of every grant: off in the core at once,
  as above; the revoke is asked with no end until the controller answers it.
  Still busy at 3 s, `standing_off` answers `"pending":true` with the
  controller's reply. A revoke refused for 30 s (gale-key's `max_key_s`, its
  longest key) is told once in the log and marked `overdue` in
  `keying.standing_waiting`. A revoke drops a grant of its mode still being
  asked, so that grant never lands.

### key_status

`{"cmd":"key_status"}` → `keying` as in `status`, `controller` (the reply), and
`station`, the parts of the controller's status the kiosk shows:

    "station":{"ready":true,"keyed":false,"ptt":"rts",
               "why_not":[],"grants":[{"service":"S","mode":"routing"}],
               "channel":{"label":"<LABEL>","service":"S","since":"2026-11-26T15:00:00Z","source":"controller"},
               "waiting":[{"service":"S","channel":"<LABEL>","why":"..."}]}

`station.channel` is the core's `radio_channel` (see status): the
controller's report of the radio's channel and its service. `station.grants`
carries the controller's active `{service, mode}` grants, as `status.keying.grants`
does. Older controller replies that give only a mode still appear as mode
strings. `waiting` is why
a send waits or was refused, from the controller's `status`. `station` is
there only when the controller answered.


## Steps: the dummy-load, bench, PTT and first on-air steps, and the dummy-load clear (Network management)

The station's four steps, and the clear of the dummy-load confirmation, are on the kiosk's step screen (greybeard-ale `docs/gale-tx.md`, "The
steps on the screen"; `docs/station-controller.md`, "Local requests: the steps"). The chain is
kiosk, core, station controller, gale-key, root approver, and each takes a step only from the one
before. The core passes each step on and holds only its prepare's token. It never takes a step by
itself: no schedule, no automatic mode, no standing grant, no retry. A step reaches the
controller only from an operator's act: `step_prepare`, then `step_confirm` with `confirm` `Y`.

The core asks the controller on its local socket (`--controller-socket`), from its own unit: the
controller takes `step_prepare`, `step` and `step_cancel` only from the core's unit, by the peer
check of its SIS sockets. No call and no frequency crosses: any member named for a frequency, a
dial or a call is left out of every reply, and any text that names a frequency or this station's
call is replaced. The step's audio tone ("a 1000 Hz tone") is not a radio frequency and is shown.
Nor is an ISO 8601 date-time ("2026-11-29T16:52:07.123Z", with or without a fraction, with Z or
an offset): times are shown as the controller gives them.
Every step call answers the controller in one shape, as channels_reload does:

- **It refuses** (its reply has `ok` false): `{"ok":false,"error":"the station controller: <reason>"}`.
  `reason` is its reason as it gives it, and `exit` is there when it gives one. Nothing of a refusal
  is nested.
- **It does not answer**: `{"ok":false,"error":"the station controller isn't answering: <why>"}`.
- **It answers ok**: `ok` true, with the call's own fields below.

| step | keys | `service` | typed answer |
|---|---|---|---|
| `dummy_load` | nothing | not sent | `DUMMY LOAD` |
| `dummy_load_clear` | nothing | not sent | the controller's |
| `bench` | the dummy load | required | `y` |
| `ptt_line` | nothing | not sent | `IT KEYED` |
| `first_on_air` | on air | required | `ON AIR` |
| `ale_answer` | nothing | required | `ALE ANSWER` |

The dummy-load confirmation holds until the operator clears it or the antenna setup changes; it does
not expire by time (greybeard-ale `ROADMAP.md` section 4.1 rule 8). `dummy_load_clear` is the
operator's clear of it, and the API takes it as a fifth step name (`ale_answer`, below, is the sixth). It is a step of its own: it keys nothing, has no service, and has its own
question, typed answer and token, all from the controller, as `dummy_load`'s are. The core passes it
on as it passes `dummy_load`, and never clears the confirmation by itself.

`ale_answer` is the sixth step: the operator's grant of the ALE answer, the standing mode `ale`
(standing_prepare, standing_off, above), given through the steps walk the way the dummy load is
set. It keys nothing itself and takes no tone and no channel, but it is for one service, so
`service` is required, as for `bench`. Its question and typed answer are the controller's, and the
core relays them unchanged, as it relays `dummy_load`'s; the controller's typed answer is
`ALE ANSWER` and its question "Answer ALE calls to this station's own address, under automatic
control, until the run ends or it is turned off." Under EMCON it is refused, as a standing mode
is. It is turned off by `standing_off {mode:"ale"}`.

### steps

`{"cmd":"steps"}` (read only) → `{"ok":true,"steps":{...}}`, the controller's `steps` reply as it
gives it, less any call or frequency, with every member the controller reports (a `dummy_load_clear`
member too, when it reports one):

    "steps":{"ok":true,"ptt":"rts",
      "dummy_load":{"ok":true,"why":"","written":"...Z","age_s":600,"left_s":null,"attested":"agent"},
      "bench":{"ok":true,"why":"","at":"...Z","age_s":480,"ptt":"rts","service":"S","channel":"<LABEL>",
               "result":"keyed","keyed_s":5.4,"unkey":"sent"},
      "ptt_line":{"ok":false,"why":"...","written":null,"ptt":null,"attested":null},
      "first_on_air":{"ok":false,"why":"...","written":null,"attested":null},
      "next":"ptt_line",
      "held":{"step":"bench","claim":"C-1a2b","service":"S","channel":"<LABEL>","state":"prepared","left_s":95}}

`left_s` is the controller's, passed on: the core computes no time left. The dummy-load confirmation
does not expire by time, so a controller that gives no expiry gives `left_s` null, and the core
passes the null. `held` is null when no step is held. `steps` is there only when the controller answered ok. On a
station whose radio is a radio head that keys itself and has no gale-key, the controller answers
`steps` itself: `ok` true, each step's `why` saying why it does not apply there, and `next` null.
The core passes that reply on unchanged. A controller that refuses `steps` gives
`{"ok":false,"error":"the station controller: <reason>"}`, so the screen shows why. A station with
no controller socket set gives `ok` false with the `error` why, and one whose controller does not
answer gives "the station controller isn't answering" with its why.

### step_prepare

`{"cmd":"step_prepare","step":"bench","service":"S"}` (`channel` optional) →

    {"ok":true,"prepare_id":"SP-0123456789abcdef","expires_s":120,
     "confirm":{"kind":"step","step":"bench","question":"...","phrase":"y",
                "service":"S","channel":"<LABEL>","ptt":"rts","tone_hz":1000,"tone_s":5}}

The core sends `{"cmd":"step_prepare","step":STEP}`, and for `bench` and `first_on_air` the
`service` and, when given, the `channel`; for `ale_answer` the `service` only, and `confirm`
carries `service` and no channel, ptt or tone. With no `channel` the controller takes the service's send
channel, and `confirm.channel` names it. `service`, `channel`, `ptt`, `tone_hz` and `tone_s` are
there only when the controller gives them. The core holds gale-key's one-shot token against
`prepare_id`. The token never leaves the core: not in a reply, not in the log.

**No bench item.** The core takes no bench item fields (`item_shape`, `item_f0_hz`, `item_f1_hz`,
`item_s`, `item_level_dbfs`, `item_tone_hz`, `item_from_dbfs`, `item_to_dbfs`, `item_step_db`,
`item_stair_s`, or any other `item_*`). Sweeps and level stairs are the engineering kiosk's, which
builds and keys its own. A `step_prepare` that carries any `item_*` field is refused, whatever the
step, and nothing is sent; it is never sent without the field.

The token is held as a y dialog's is (key_prepare, above): it belongs to the connection that
prepared it, is confirmed only there and is dropped when that connection closes. Its life is the
controller's `expires_s`, at most gale-key's 120 s, counted from when the core sent the prepare, so
it never outlives gale-key's token. A new prepare of the same step drops the token held before it.
`dummy_load` and `dummy_load_clear` are two steps: each prepare holds its own token, neither drops
the other's, and neither's typed answer confirms the other.

Refused, with nothing sent: a step not one of the six (`dummy_load`, `dummy_load_clear`, `bench`,
`ptt_line`, `first_on_air`, `ale_answer`); `bench`, `first_on_air` or `ale_answer` with no
`service`; a step that keys, or `ale_answer`, under EMCON; any `item_*` field; no controller socket set. Refused by the controller, as
"the station controller: <reason>": "a step is under way", "the radio is not free (...)", a table's refusal, and every
gate gale-key runs. A summary naming another step, service or channel than the one asked for, a
reply with no token or no typed answer, or a prepare that went unanswered is not held, and the core
sends `step_cancel` so the controller's claim is released.

### step_confirm

`{"cmd":"step_confirm","prepare_id":"SP-...","answer":"<the typed answer>","confirm":"Y"}` is a
send, through the gate key_confirm uses. The core sends
`{"cmd":"step","step":STEP,"token":"...","phrase":ANSWER}` →

    dummy_load, ptt_line: {"ok":true,"step":"dummy_load","marker":{"name":"DUMMY_LOAD_CONFIRMED","written":"...Z"}}
    dummy_load_clear:     {"ok":true,"step":"dummy_load_clear"}, and marker when the controller gives one
    ale_answer:           {"ok":true,"step":"ale_answer"}, and marker when the controller gives one
    bench, first_on_air:  {"ok":true,"step":"bench","exit":0,"reason":"","keyed":true,"keyed_s":5.4,"unkey":"sent"}

A step that keys nothing carries `marker` only when the controller gives one. The controller's exact
`dummy_load_clear` reply is defined in greybeard-ale `docs/station-controller.md`. A `first_on_air` reply also carries `marker` (`{"name":"ON_AIR_ENABLED","written"}`, or null) and
`marker_why`. A step that keys is answered when its key ends: the core waits up to 160 s for it
(the controller's own wait on gale-key is 150 s, gale-key's 120 s key cap and 30 s), and up to
45 s for a step that keys nothing. A key that ended badly is the controller's refusal, `"error":"the
station controller: <reason>"`, with its `exit`, `reason`, `keyed`, `keyed_s` and `unkey` beside it at
the top level. A step that went unanswered gives "the station controller isn't answering (<why>)",
and, for a step that keys, that its result is unknown: read `steps` before stepping again.

Refused, and nothing is sent:

- without `confirm` of `Y` (the core never makes up a Y; the dialog stays held);
- sooner than 0.5 s after the prepare (still held);
- after `step_cancel`, after the token was used, once it is past its life, or after its
  connection closed: prepare again;
- on another connection than the one that prepared it;
- for a `prepare_id` of key_prepare's or standing_prepare's (and key_confirm refuses a step's);
- for a step that keys, under EMCON (still held);
- when `answer` is not the step's typed answer, exactly as the prepare gave it. That spends the
  token: nothing is keyed or written, the core sends `step_cancel`, and the step is prepared again.

### step_cancel

`{"cmd":"step_cancel","prepare_id":"SP-..."}` → `{"ok":true,"prepare_id":"SP-...","dropped":true,"released":true}`.
The core drops the token and sends `{"cmd":"step_cancel"}`; `released` is the controller's word
that it released the step's claim. Send it when the operator answers No or leaves the step. A
`prepare_id` held by another connection is refused and nothing is sent. One the core no longer
holds (spent, expired, closed) still sends `step_cancel`, unless a step that keys is held in the
core under another `prepare_id`. When the controller refuses ("the step's key is under way: it is
released when the key ends"), `ok` is false with "the station controller: <reason>", and the
core's token is dropped all the same. A dialog dropped when its connection closes, or at its life's end, sends nothing: the
controller ends a held step with its claim, at most 120 s after the prepare.

In training every step call (`steps`, `step_prepare`, `step_confirm`, `step_cancel`) is refused,
"training: the station's steps are not taken in practice", and nothing is sent.

## ALE calls: ale_call_prepare, ale_call_confirm, ale_call_cancel, ale_calls, ale_call_release (Data link: link control)

The operator places a 2G ALE call (MIL-STD-188-141B Appendix A [6]) from the kiosk's
station book (gale-web's BOOK, `l` on the picked entry; greybeard-ale `docs/station-controller.md`,
"ALE link control"). This is link control [141B D.4.2.8.1]:
the core asks the station controller for a link to a station, or a call to several, by ALE address, and the
controller reports who is linked. SIS carries no link request, so the request is the controller's
local `claim` with `to` (greybeard-ale `docs/station-controller.md`, "ALE link control"). The
controller tunes, reads back, and keys each frame of the call (the call, the acknowledgment, the
TWAS) as one gale-key order under the claim, control `local`, through every gate an operator's
burst passes. **The call is an operator transmission.** It is placed only on the operator's y,
and never under a standing grant: `ale` covers only the called station's answer to a call to its
own address, and the controller keys an operator claim's frames under no standing mode. The core
places no call by itself: no schedule, no automatic mode, no retry.

### The address: `to`

`to` is always one string: in the request, the y's summary, the claim and `ale_calls`. It names one
of four calls, each as 141B Appendix A defines it [6]:

| `call` | `to` | 141B |
|---|---|---|
| individual | 1 to 15 of A-Z and 0-9, the controller's own rule. A net address has the same form. | A.5.2.4.4, A.5.2.4.5 |
| group | Two or more individual addresses joined by single commas, no spaces, in call order: `BOB,EDGAR,SAMUEL`. Each address appears once. All the addresses come to at most 12 ALE words (three characters a word), with at most 5 different first words (a short address's first word stuffed with `@`). | A.5.2.4.6, A.5.5.4.3, A.5.2.4.3 |
| allcall | The global AllCall `@?@`, alone; or a selective AllCall `@A@`, where `A` is one of A-Z and 0-9; or more than one selective AllCall joined by commas, `@A@,@B@`, sent by group addressing. | A.5.2.4.7, A.5.5.4.4 |
| anycall | The global AnyCall `@@?`, alone; or a selective AnyCall `@@A`, or a double selective AnyCall `@AB`; or more than one of them joined by commas, sent by group addressing as for the AllCall. | A.5.2.4.8, A.5.5.4.5 |

**Why one string, with commas.** 141B has no group address of its own: a group call is the
sequence of the called stations' own individual addresses (A.5.2.4.6), and their order in the
leading call sets each station's response slot (A.5.5.4.3.4). So `to` lists the member addresses,
in that order. It is a string and not a JSON array because the core's request is one flat JSON
object, and because `ale_calls` rows (the contract's `AleCallState`) and the controller's
`status.linked` and `status.ale.last` already carry `to` as a string. The comma is not in the Basic
38 subset (A.5.2.4.2), so it can never be read as part of an address. The controller splits `to` on
commas, checks it by the rules in the table, and builds the frames from it: the unique first words in
rotation, THRU and REP, during the scanning call, and the full addresses with TO and REP in the
leading call (A.5.5.4.3.1, A.5.5.4.3.2). The core and the controller check `to` by the same rules.

The y's summary, the claim, and `ale_call_confirm`'s answer carry `call` (`group`, `allcall` or
`anycall`) for a collective call. An individual call's carry no `call`, exactly as before.

Refused, with the rule and why, and nothing is sent:

- a wildcard (`?` anywhere but the global AllCall and AnyCall, including `@A?`, `@?B` and `@??`)
  (A.5.2.4.9, Table A-XI). Wildcard calls are not placed.
- the null address `@@@`, which is directed to no station (A.5.2.4.11).
- the in-link address `?@?`, which is used only inside a link (A.5.2.4.12).
- a list that mixes individual addresses, AllCalls and AnyCalls. AllCall and AnyCall addresses are
  the only addresses of their call (A.5.5.4.4, A.5.5.4.5).
- the global AllCall or AnyCall in a list.
- an empty member (`BOB,,SAM`, `BOB,`, a space).
- an address twice. In a group call a station's address appears once (A.5.2.4.6). A.5.2.4.7 lets a
  selective AllCall list repeat a character; the repeat selects no more stations, so the core asks
  for it once.
- more than 12 words or 5 different first words (A.5.5.4.3).

**The options on a collective call.** Each refusal below comes at the prepare, before the
controller is asked anything:

- `follow_on`: refused. AQC-ALE has no group call (A.5.2.4.6 note, A.5.8.1.4.3). An AllCall makes no
  handshake and no link to move (A.5.5.4.4). The controller's follow-on moves the link with the one
  station called (greybeard-ale `docs/ale-follow-on-channel.md`), and an AnyCall names no station
  (A.5.2.4.8).
- `lqa_poll`: refused. An AllCall requests no response (A.5.2.4.7, A.5.5.4.4). A group call and an
  AnyCall are answered in slots by several stations (A.5.5.4.1), and an LQA poll's outcome is one
  station's measurement both ways (`AleLqa`). A.5.5.4.5 lets an AnyCall ask for LQA in its slotted
  responses, but the core does not report it.
- `lqa_select`: refused. The controller ranks channels by one station's LQA, and a collective call
  names no one station. Choose the channel.
- `amd`: accepted, as for an individual call. The message section is part of a group call's frame
  (A.5.5.4.3.3), and of the AllCall and AnyCall frames (A.5.5.4.4, A.5.5.4.5).

The service must be one the core has a table for.

### ale_call_prepare
If `ale_calls.ale` advertises the corresponding capability, prepare accepts
`lqa_poll` Y for a link quality poll or `lqa_select` Y to ask the
controller to choose a channel (each Y or N, as every flag; true and false
are read the same). LQA selection and an explicit `channel` are
mutually exclusive. The summary includes `lqa_poll`, `lqa_select`, and
`lqa_ranked`. If selection falls back to the configured send channel,
`lqa_ranked` is false. The prepare holds the exact channel and poll choice
for operator confirmation.


For an AQC follow-on call, include `"follow_on":"data"` or
`"follow_on":"voice"` in `ale_call_prepare`. The confirmation summary
includes the role, and `ale_call_confirm` forwards the prepared role
to the controller. A confirmation cannot replace it. The controller
checks the selected calling channel and traffic role against the
local service and channel tables. Omitting `follow_on` places an
ordinary ALE call.

`{"cmd":"ale_call_prepare","service":"S","to":"<ADDRESS>"}`, or with the operator's pick of channel,
`{"cmd":"ale_call_prepare","service":"S","to":"<ADDRESS>","channel":"<LABEL>"}` →

    {"ok":true,"prepare_id":"AC-0123456789abcdef","expires_s":120,
     "confirm":{"kind":"ale_call","to":"<ADDRESS>","service":"S","channel":"<LABEL>","control":"local"}}

The core reads the controller's `status` and holds the y. `channel` is the channel the operator
picked, when the request names one (BOOK picks the channel; Alex, 2026-12-01): the calling station
chooses the channel it calls on (MIL-STD-188-141B A.5.5.2.3). It must be a channel of the service in
this core's channel plan, by its label or designator, and the reply names it by its label; the
controller checks it again as it checks every claim's channel, and tunes it before the call. Without
a pick, `channel` is the controller's `send_channel` for the service, as before. Either way the call is
placed there, and the claim names it. As with
`key_prepare` on the controller link, the y is the core's own and no gale-key token is held. The
dialog belongs to the connection that opened it, lasts 120 s, and is confirmed only there; a new
prepare on the same connection drops the one before. Refused, with nothing held and no claim
sent: no `service`, a `to` that is none of the addresses above, an option that does not apply to a
collective call, EMCON on, no controller socket set,
a controller that does not answer, a controller whose `status.ale.radio` is null (no ALE link
control: its `why`), a service with no `send_channel` (when no channel is picked), and a picked
channel that is not a channel of the service in the channel plan (or a core with no station book).

### ale_call_confirm

`{"cmd":"ale_call_confirm","prepare_id":"AC-...","confirm":"Y"}`, sent on the keyboard y. The core
sends the controller

    {"cmd":"claim","owner":"core","service":"S","kind":"operator","to":"<ADDRESS>","channel":"<LABEL>"}

and, for a collective call, with its `call`:

    {"cmd":"claim","owner":"core","service":"S","kind":"operator","to":"BOB,EDGAR,SAMUEL","channel":"<LABEL>",
     "confirmed":true,"call":"group"}

with no `hold_s` (the controller's `claim-max-s`), and answers

    {"ok":true,"kind":"ale_call","claim":"C-1a2b","to":"<ADDRESS>","service":"S","channel":"<LABEL>","granted":true}

and, when the claim waits in line, `granted` false and `waiting` with the controller's why. The
answer means the call is asked for, not that the link is up: read `ale_calls`. Refused, and nothing
sent: without `confirm` of `Y`; sooner than 0.5 s after the prepare; after `ale_call_cancel`, after
its y, past 120 s, or on another connection; under EMCON (still held). `key_confirm` and
`step_confirm` never take an ALE call's dialog, and `ale_call_confirm` never takes theirs. A
controller that refuses the claim gives `"error":"the station controller: <reason>"`, and nothing
is kept. One that cannot be reached gives "isn't answering ... not sent"; one that took the claim
and did not answer gives "isn't answering ... it took the call: read ale_calls".

### ale_call_cancel

`{"cmd":"ale_call_cancel","prepare_id":"AC-..."}` → `{"ok":true,"prepare_id":"AC-...","dropped":true}`.
Send it when the operator answers No or leaves the dialog. Nothing is sent to the controller. A
dialog held by another connection is refused. `key_cancel` never drops an ALE call's dialog.

### ale_calls

`{"cmd":"ale_calls"}` (read only) → the controller's `status`, read for the kiosk:

    {"ok":true,
     "ale":{"radio":"ft897d","running":true,"lqa_poll":true,"lqa_select":true,"service":"S","why":"",
            "lqa":[{"service":"S","to":"<ADDRESS>","channel":"<LABEL>","failed":false,
                    "lqa":{"rx_ber":2,"rx_sinad":18,"tx_ber":4,"tx_sinad":15}}]},
     "calls":[{"claim":"C-1a2b","to":"<ADDRESS>","service":"S","channel":"<LABEL>","placed":"...Z",
               "state":"linked","why":"","since":"...Z","at":"",
               "reply_ms":1043.5,"twr_ms":1306.7,"reply_early_ms":4.0,
               "reply_unmeasured":["rx_path","tx_start"],"reply_tx_start_ms":45.2,"reply_rx_path_ms":12.3,
               "lqa":null}],
     "linked":[{"to":"<ADDRESS>","role":"caller","service":"S","channel":"<LABEL>","since":"...Z"}],
     "answers":[{"from":"<ADDRESS>","service":"S","channel":"<LABEL>","result":"linked","why":"","at":"...Z",
                 "answer_tx_ms":802.0,"answer_order_ms":3.1,"answer_gate_ms":63.0,"answer_send_ms":7.0,
                 "answer_ptt_ms":175.0,"answer_play_ms":null,"answer_sum_ms":1050.1,"answer_rx_ms":104.9,"lqa":null},
                {"from":"<ADDRESS>","service":"S","channel":"","result":"refused","why":"...","at":"...Z",
                 "answer_tx_ms":null,"answer_order_ms":null,"answer_gate_ms":null,"answer_send_ms":null,
                 "answer_ptt_ms":null,"answer_play_ms":null,"answer_sum_ms":null,"answer_rx_ms":null,"lqa":null}]}

- `calls`: the last 8 calls placed here, newest first, kept in memory (a restart forgets them).
  `state` is `linked` while `status.linked` holds the call's claim; otherwise the newest outcome
  `status.ale.last` gives for it, `linked`, `failed` (with the controller's why, for example "no
  response") or `ended` (released); otherwise `calling` while a radio holds the claim, `waiting`
  while it is in line (with why), and `ended` with "no outcome" once the controller no longer has it.
  `at` is when the controller gave the outcome `state` is read from (`status.ale.last`'s `at`): for
  `ended` and `failed`, when the link ended or the call failed. It is empty when `state` comes from
  anything else, and with no outcome. gale-web's MAIN shows a link's end with it (greybeard-ale
  `docs/ale-link.md`, "MAIN's link line"; MIL-STD-188-141B A.5.5.3.5).
  `reply_ms` is where the called station's reply started, in ms after this station's call left the
  air, as the controller measured it at the caller; `twr_ms` is Twr beside it (MIL-STD-188-141B
  Appendix A, 10 Tw, 1306.7 ms); `reply_early_ms` is the most `reply_ms` can read early, and null
  when that is not bounded (the call's end was the key's, not its player's); `reply_unmeasured` names
  the terms not in it (greybeard-ale `docs/ale-link.md`, "The reply's start": `rx_path`, `tx_start`
  or `tx_tail`, and `decoder_refine` or `first_word_lost` when they apply). `reply_tx_start_ms` and
  `reply_rx_path_ms` are the late terms the controller measured, each only for a term named in
  `reply_unmeasured` and null when it was not measured: the call's player start-up to its sound card's
  start, and the receive path's least lag to ale-link (greybeard-ale `docs/ale-link.md`, "The reply's
  start"). `reply_ms` is not moved by them. All six come from the newest outcome of the call in
  `status.ale.last` that carries `reply_ms`, so they stay after the link ends. Before the
  controller gives them, `reply_ms`, `twr_ms`, `reply_early_ms` and the two measured terms are null
  and `reply_unmeasured` is empty. `state` is `polled` for an individual LQA poll that completed
  (greybeard-ale `docs/ale-link.md`, "Individual LQA polling"), and `lqa` is its measurement both
  ways from that outcome: `rx_ber` and `rx_sinad`, how this station heard the called station, and
  `tx_ber` and `tx_sinad`, how the called station heard this station, as it reported them (BER the
  MIL-STD-188-141B Table A-XIII code, SINAD in dB, each 0 to 30, null for 31 or none). `lqa` is
  null in every other state. A row is the contract's `AleCallState`.
- `linked`: every link now, those this station called (`caller`) and those it answered (`called`).
- `answers`: the controller's outcomes for calls to this station (`role` `called` in
  `status.ale.last`), newest first: `linked` when it answered, and `refused` when it would not
  answer, with the controller's why ("no standing grant for ale in service S: ..."), so the kiosk
  shows a call it did not answer without the grant, and `released` or `failed` when an answered link
  ends (the controller's why). `channel` is the label the call was answered on, and empty for a call
  not answered; `at` is when the controller gave the outcome. With each, the answer phase by phase as the
  controller timed it, in ms, each from the stamp before it that was taken (greybeard-ale
  `docs/ale-link.md`, "The answer's timing"): `answer_tx_ms` the call's decoded end to ale-link's
  answer frame, `answer_order_ms` to the controller's order, `answer_gate_ms` to the DUMMY LOAD
  attestation read back, `answer_send_ms` to draws-send's start and `answer_ptt_ms` to the Pi's PTT on
  (a radio head, the Pi's clock), `answer_play_ms` to gale-key's player start, `answer_sum_ms` the
  call's decoded end to the last of them, and `answer_rx_ms` the receive path's least lag to ale-link,
  on the sender's clock. Each is null where the controller gave none; a refused call has none.
  `result` `polled` is an LQA poll this station answered, with `lqa` its measurement both ways as
  in `calls`; `lqa` is null for every other result. A row is the contract's `AleAnswer`.
- `ale.lqa`: the controller's LQA store (`status.ale.lqa`), read only: per service, station
  (`to`) and channel label, the newest measurement both ways (`lqa`, as in `calls`), or `failed`
  true with `lqa` null when the newest outcome there was no response. BOOK's pick shows it beside
  each channel. A row is the contract's `AleLqaStored`.
- `ale.why` says why there is no ALE link control (`ale.radio` empty).

Labels and addresses only: no dial and no frequency. A controller that refuses or does not answer
gives ok false with why.

### ale_call_release

`{"cmd":"ale_call_release","claim":"C-1a2b"}` → `{"ok":true,"claim":"C-1a2b","to":"<ADDRESS>","released":true,"why":""}`.
The operator ends a call placed here: the core sends the controller `release`, which keys the TWAS
under the claim and ends the link (the controller answers `released` false, with why, while the
TWAS is under way; the claim ends with the link). A claim this core did not place is refused and
nothing is sent.

In training every ALE call is refused, "training: no ALE call is placed in practice", and nothing
is sent.

## Round-trip test: roundtrip_status, roundtrip_start (Application)

The kiosk's STEPS entry "Run test" runs greybeard-ale's round-trip test, `gale-roundtrip.service`
(greybeard-ale ROADMAP.md stage 3 item 10, section 4.1 rules 4 and 9). The test keys both radios
into their dummy loads. The core does not run the test. It reads the summaries the harness writes,
and it starts the unit through a trigger file. The core needs no sudo and passes nothing to the
unit, which reads everything from `/etc/greybeard-ale/gale-roundtrip.env`.

Two host settings (appliance.conf, or the command line) say where the files are:

- `roundtrip-dir DIR`: the harness's summaries (default `/var/lib/gale-roundtrip`). greybeard-ale
  makes the directory 0755 and its files 0644.
- `roundtrip-trigger PATH`: the trigger file (default `/run/gale-roundtrip/start`). greybeard-ale
  makes the file's directory writable by the core's user (tmpfiles) and ships
  `gale-roundtrip-start.path`, a root path unit that watches the trigger and starts
  `gale-roundtrip.service`. The unit's ExecStartPre removes the trigger.

### roundtrip_status

`{"cmd":"roundtrip_status"}` (read only) →

    {"ok":true,"dir":"/var/lib/gale-roundtrip","unit":"inactive",
     "preflight":{"run_id":"...Z","tier":"T3","result":"pass","started":"...Z","ended":"...Z",
                  "first_failure":null,"text":"PASS PREFLIGHT (10 s)\n"},
     "last":null,"last_why":"no run yet"}

- `preflight` comes from `<dir>/preflight.json` and `last` from `<dir>/last.json`, each with the
  `.txt` of the same name beside it. `text` is that `.txt` as the harness wrote it: at most 40
  lines, already masked, written by rename. `first_failure` is the harness's object, or null. A
  field missing from the file, or not of its kind (a string, or an object for `first_failure`), is
  null.
- A summary is null, with `preflight_why` or `last_why` beside it, when its `.json` or its `.txt`
  is missing, is over 16 KB, is not a plain file or can't be read, or when the `.json` is not a JSON
  object. A missing `.json` gives "no run yet". The why is there only when its summary is null.
- `unit` is `gale-roundtrip.service`'s state. The core runs
  `/usr/bin/systemctl show -p ActiveState --value gale-roundtrip.service` with no shell and waits
  for it at most 2 s. The state is `active`, `inactive`, `failed`, `activating` or another
  state systemd names. When systemd does not answer, `unit` is null and `unit_why` says why: the
  program can't be run, exits with an error, gives no state, or takes longer than 2 s.
- Every string passes through the scrub that all text from another program gets: printable ASCII
  only, and a string that names a frequency is replaced by a fixed line. `text` is scrubbed line by
  line.
- It writes nothing. In training it answers as it does outside training, with `"training":true`.

### roundtrip_start

`{"cmd":"roundtrip_start","confirm":"Y"}` → `{"ok":true,"unit":"activating"}`

The core creates the trigger file. It writes a new file in the trigger's directory and renames it
onto the trigger path. It answers at once and does not wait for the unit. The screen follows the
run through `roundtrip_status`. gale-web classes the call TRAFFIC, so it is sent only after the
keyboard y.

It is refused, and nothing is written, in this order:

1. without `confirm` of `Y`: "confirm=Y is the operator's y: nothing is started";
2. in training: "training: the round-trip test keys the real radios and is not run in practice";
3. under EMCON: "EMCON is on: nothing keys";
4. when the station's steps (`steps`, above) do not give `dummy_load.ok` true: "the dummy load
   is not confirmed on this station: confirm it on STEPS (Dummy load confirmed, Enter) first".
   When the steps can't be read (no controller socket, or the controller refuses or does not
   answer), the refusal is "the dummy load's confirmation can't be read: WHY";
5. when `unit` is `activating` or `active`: "a round-trip test is already running". When
   systemd does not answer, the refusal is "the round-trip unit's state can't be read: WHY";
6. when the trigger's directory does not exist (a station with no round-trip unit, such as Har):
   "this station has no round-trip unit".

A symbolic link, or anything but a plain file, at the trigger path is refused, and nothing is
written: "the round-trip trigger PATH is not a plain file: nothing is written". A trigger that
can't be written is refused with "the round-trip trigger can't be written: WHY".

## References

[1] CCEB, *Tape Relay Procedures*, ACP 127(G).

[2] CCEB, *Common Instructions Teletype (Teleprinter) Procedures*, ACP 126(C).
No public edition was available to read. This is the edition to check against
when verifying the sample-based forms.

[3] CCEB, *Communication Instructions Internet Protocol (IP) Services*, ACP 201(A).

[4] USMCEB, *ACP 127 US SUP-1(K) Correction 1-1*, addition to para. 203.A.

[5] DoD, *Interoperability and Performance Standards for Medium and High Frequency Radio Systems*,
MIL-STD-188-141B, Appendix D.

[6] DoD, *Interoperability and Performance Standards for Medium and High Frequency Radio Systems*,
MIL-STD-188-141B, Appendix A, A.5.2.4 (Addressing), A.5.5.4 (One-to-many calling) and A.5.8.1.4
(AQC-ALE address formats).
