# Pre-Stage-8 follow-up bench evidence

The December 10 work order was supplied directly in chat. Runs below use local, isolated worktrees without station hardware. Tyr owns Choice 6 on the stations.

## Claim 1.8 — SIS

Core commit `a5011b912009762b6a065060db8d148402cb6995`.

```sh
cmake -S "$core/src/appliance-core" -B "$build"
cmake --build "$build" --target test_sis_controller -j 4
ctest --test-dir "$build" -R '^test_sis_controller$' --output-on-failure --no-tests=error --timeout 60
```

The test command exited 0. One test passed in 34.76 seconds. The simulated controller cases in `src/appliance-core/tests/test_sis_controller.cpp:1129–1177` accept a frame above 2048 bytes with a 4096-byte bind and reject it with a 2048-byte bind. This is a **FAIL** for the fixed-ceiling wording and bench evidence for the negotiated ceiling.

The local greybeard-ale commit `147e7492` corrects the roadmap's MTU and ARQ confirmation wording and updates the README's Stage 6 description. It has not been pushed.

## Additional Core T0 checks

The eight targets below were built with `cmake --build "$build" --target test_ale_call test_acp127 test_acp127_ops test_compose test_route_next test_ops test_groundzero test_no_service_names -j 4` at the same Core revision.

```sh
ctest --test-dir "$build" -R '^test_(ale_call|acp127|acp127_ops|compose|route_next|ops|groundzero|no_service_names)$' --output-on-failure --no-tests=error --timeout 60
```

Exit 0, eight of eight passed in 18.34 seconds.

| Claim | Evidence |
| --- | --- |
| 1.14 | The existing `test_ale_call` verifies address rejection. The test passes and confirms the current API behavior that fails the group-call claim. It does not exercise successful group calls. |
| 1.17–1.19 | The ACP 127 and compose tests passed. Treat these as fixture evidence. A fixture test alone cannot settle interoperability or standard conformance. |
| 3.8, 6.1, 6.2 | The Core operations, route selection and service-name tests passed. The full operator workflows and cross-repository behavior still require their own checks. |
| 5.11 | PASS for the isolated sealed-box rally scenario. `test_groundzero.cpp:550` sets the simulated seal date four years earlier and the test exercises the rally. |
| 5.10, 6.12 | The Ground Zero fixture passed. The rebuilt hardware and first-start claim still needs its own coverage. |

## Claim 4.1 — menu harness fixture

Web revision `147e7492` has documentation-only changes relative to `2a1ea777`. The menu tests use a dummy repository, fake deployment helpers and fake SSH. No station was accessed.

```sh
timeout 60s python3 -m unittest discover -s tests -p 'test_test_menu.py'
timeout 60s python3 -m unittest discover -s tests -p 'test_test_menu.py' -k AleLeg
```

The full fixture suite exceeded the outer timeout and exited 124. The narrower run exited 1 with two failures out of 12. In `test_choice_6_runs_the_leg_after_t3_then_turns_ale_answers_off_on_both` and `test_the_run_never_asks_anything`, the expected final ALE leg is the reply-window check. The actual final leg polls LQA before cleanup. The menu fixture fails. This result does not establish that the live run or the non-interactivity requirement failed.

The focused menu fixture was fixed in local greybeard-ale commit `bc1a70f0`. The same `-k AleLeg` command then exited 0 with 12 passing tests in 9.115 seconds. That result covers the modeled ordering and non-interactivity cases. A full suite result is separate.

## Station evidence from saga

Read-only review of `~/greybeard-ale/local/test-menu/20261210T023359Z-6.log` on saga. No station command was run by Codex. Manifest verification for both endpoints identifies Web `7666153cda17` and Core `a5011b912009` at lines 220 and 222. The full hashes resolve to `7666153cda17b471a27f417d550bc43ab271cbfb` and `a5011b912009762b6a065060db8d148402cb6995`. Web predates PR 189, so the run is pinned historical evidence.

| Claim | Station result | Log line |
| --- | --- | --- |
| 1.9 | PASS for live reply windows and SIS delivery in both directions | 707 |
| 2.6 | PASS for EMCON grant revocation on both endpoints | 709 |
| 1.11 | PASS for the RLSU and 5066 ARQ step in both directions | 710 |
| 1.15 | FAIL for MELPe 2400. The far Core had no matching decoded clip. The voice step exited 1. | 654, 688, 711 |
| 6.11 | Machine mode and auto-QSL passed in both directions. This step does not cover three-station routing. | 708 |
| 1.1, 1.13 | The payload-mode and per-service LQA steps were not run after the voice step stopped the run. | 720, 725 |

### Full menu fixture retest

At Web `bc1a70f0`, `timeout 150s python3 -m unittest discover -s tests -p 'test_test_menu.py'` exited 1. It ran 116 tests in 66.288 seconds with six failures in the Choice6, TxPathSteps and VoiceStep fixture groups. The focused AleLeg checks passed. Claim 4.1 still needs a green full harness run and confirmation that the fixture expectations cover the intended current order.

### Earlier successful station run

Saga log `~/greybeard-ale/local/test-menu/20261209T220620Z-6.log` identifies Web `4c78e257490678865726b53ec4332a716e57bc11` and Core `936526633f9771f856cb1cb4fa19bdf9b68b6d55` in the manifest checks at lines 227 and 229.

| Claim | Result at those tips | Log lines |
| --- | --- | --- |
| 1.1 | PASS for 75S and 75L in both directions with payload checks. The later run stopped before this step, so it supplies no current-tip verdict. | 723–724, 729–730, 826 |
| 1.15 | MELPe 2400 and the complete voice step passed. The later failure at a different pair of tips remains the latest voice result reviewed. | 649–656, 681–688, 818 |
| 1.13 | The per-service LQA step passed. This step did not verify polling across channels and choosing the highest-ranked channel. The later polling step is explicitly marked not run in the December 10 log at line 724. | 830 |

At Web `2ce52d54`, the same full menu fixture command exited 0. All 116 tests passed in 67.589 seconds. Only test expectations changed. The tests check the new LQA poll position and retain coverage of fail-fast cleanup. Claim 4.1 passes for this local menu fixture.

### Claim 4.7 — recovered Choice 6 landing records

| Saga log | Manifest pins | Evidence |
| --- | --- | --- |
| `20261209T071929Z-6.log` | Web `5926d93d543c`, Core `c2021a0bc418` (203, 205) | The step summary starts at 761 and has no nonzero exits. T3 (766), voice (771), and payload modes (778) report exit 0. |
| `20261209T082634Z-6.log` | Web `fefa5ad25cc8`, Core `c2021a0bc418` (206, 208) | T3 passed (511). Stage 5 machine mode and auto-QSL exited 1 (513); voice and payload modes did not run (516, 523). |

The two specifically named logs were recovered. Neither contains the literal aggregate count “371 PASS”. Other landings and the asserted total still need reconciliation before claim 4.7 is closed.

### T1 simulator primitives

Web revision `1b84ee46f07511dba041a289fe4f08914701aa20`. Both commands exited 0.

| Claim | Command | Evidence |
| --- | --- | --- |
| 2.18 | `timeout 90s python3 tools/agent_walk.py t1 --power --summary-dir "$base/marscomap-t1-power"` | Run `20261210T084559Z` passed mains, battery, low, and mains recovery on the simulator. Group D must still define the required power report fields and timing. |
| 2.12 | `timeout 90s python3 tools/agent_walk.py t1 --tuner --summary-dir "$base/marscomap-t1-tuner"` | Run `20261210T084603Z` passed the simulated provider, RF-off refusals and scan-plan handling. The keyed hardware tune remains a station verdict. |

### GPS/PPS bench evidence

Claim 2.17. Web revision `1b84ee46f07511dba041a289fe4f08914701aa20` for the host run. The firmware run used `e9d2c2d791d6a1ddca33f009414d862baf66a693`, which changes the T1 browser resolver and its regression test only.

- `python3 -m unittest discover -s tests -p 'test_gps_pps_host.py'` exited 0 with 10 passing tests in 117.071 seconds. The test feeds synthetic serial traces to the host utility.
- `timeout 60s python3 -m unittest discover -s tests -p 'test_gps_pps_firmware.py'` exited 0 with 25 passing tests in 9.347 seconds. The test runs the portable firmware harness on the host.

PASS for the planned GPS/PPS bench checks. The run did not validate physical GPS timing at a station.

### First full T1 attempt

Run `20261210T084801Z` at Web `e9d2c2d791d6a1ddca33f009414d862baf66a693` and Core `a5011b912009762b6a065060db8d148402cb6995` exited 1. The browser-path parsing fix allowed the runner to find Playwright. Input resolution, build, browser loopback and the simulator primitives passed.

- **1.5:** Appendix A transmit loopback passed 17 tests. The 108-case waveform matrix was not established by this run.
- **1.3:** The WID 0 Long ITU Poor fixture passed four seeds at −1 dB, with 18,432 bits and no wrong, missing or extra bits. This is a bench result for one mode.
- The controller-based phases stopped at setup because the Unix socket path exceeded the platform limit. The WWV phase passed an unquoted worktree path to CMake and also stopped at setup. Neither failure establishes a functional defect in the claim under test.

### Claim 1.5 — Appendix A waveform matrix

PASS. At Web `e9d2c2d791d6a1ddca33f009414d862baf66a693`, modem build key `7ce18a8261aa1632`, `ctest --test-dir "$modem_build" -R '^appa_lan_110d$' --output-on-failure --no-tests=error` exited 0 in 30.10 seconds. CTest's `Testing/Temporary/LastTest.log:132` reports 108/108 checks passed. This is the dedicated two-modem loopback matrix, separate from the 17-test transmit loopback above.

### STE checker evidence

Claim 3.5. At Web `1d8ffa73`, `python3 -I tests/test_ste_check.py` exited 0 with nine passing tests. The checker output explicitly reports warnings only and no ASD-STE100 dictionary validation. These tests support the UI language-sheet and checker components. They do not establish a single Core row selects the language across the Core text and guides.

### Claim 2.15 — recorded-decode bench collision

The recorded-decode fixture reached its worker-start assertion. At Web `1d8ffa73` plus a local diagnostic-only assertion change, `RECORDED_DECODE_BIN="$modem_build/bin" RECORDED_DECODE_WORK="$scratch" timeout 150s python3 -I tests/test_recorded_decode.py` exited 1 with one failure and one skip. The diagnostic confirmed that an already-running local decoder owns the worker's host-wide abstract Unix socket. The worker refused a second instance. Namespace creation was unavailable to the current user. The existing worker was left running. This attempt did not reach the fixture's merge and recorded-recovery assertions. The independent vector case was skipped because no vector directory was supplied.

### Claim 2.16 — store setup and catch-up

At Web `ed3cfa12`, `timeout 60s python3 -I tests/test_store_first_run.py` exited 0 with 20 tests, and `timeout 60s python3 -I tests/test_store_catchup.py` exited 0 with 28 tests. The fixtures cover store provisioning with fake disk commands and recovery of buffered data. The assertion that the engine stops without its data store still needs an engine-level check.

### Claims 5.4 and 5.5 — public export fixture

At Web `ed3cfa12`, `timeout 90s python3 -I -m unittest discover -s tests -p test_public_export.py -v` exited 0 with all 18 tests passing in 3.531 seconds. The fixture uses temporary Git repositories and does not publish.

- **5.4 FAIL for the allow-list wording.** `tools/public_export.sh:17–24,150–168` archives a selected tree after removing specified paths. The tests confirm this exclude-list workflow and fresh-history behavior. They do not establish an allow-list or approve what a candidate public release contains.
- **5.5 PASS for the Group A refusal check.** The fixture rejects an exclude entry that is absent from the selected ref. The separate decision authority is a policy-record question.

### Engineering gate fixture and release decision record

At Web `dc304135`, `timeout 180s python3 -I -m unittest discover -s tests -p 'test_eng_gates.py'` exited 0 with 47 passing tests in 9.954 seconds. The fixtures cover engineering key-log accounting, caps, watchdog, and a simulated PTT line. This is evidence for claim 2.5's engineering path. Controller-wide and deployed settings coverage remain separate.

For claim 5.5's policy component, Web baseline `2a1ea777`, `ROADMAP.md:813`, assigns the CUI/FOUO decision to Alex. This record plus the earlier missing-exclude refusal establishes the two stated audit checks. It does not classify any release contents.

### Service-table loader and simulated radio drivers

At Web `dc304135`, both local runs exited 0:

- `timeout 90s python3 -I -m unittest discover -s tests -p 'test_services.py'` passed 49 tests. This covers loader behavior and ownership checks for claims 6.2 and 6.7. It does not verify a shipped appliance's actual permission manifest.
- `timeout 90s python3 -I -m unittest discover -s tests -p 'test_radio_drivers.py'` passed 36 tests. This covers the software drivers with simulated devices and the addition of a second receiver by a table row. It supplies bench evidence for 2.2, 2.13, 6.3, and 6.5. Real-radio family coverage remains a station check.

### Focused keying checks

At Web `dc304135`, the full fake-device `test_gale_key.py` suite exited 124 at the 180-second outer timeout. A focused rerun exited 0 with all eight selected tests passing in 16.224 seconds:

```sh
timeout 90s python3 -I -m unittest discover -s tests -p test_gale_key.py \
  -k line_ptt_never_asserts -k cat_ptt_on_in_the_host_file \
  -k a_root_peer_outside_the_controller -k hourly_cap -k maximum_key_time
```

The focused checks cover simulated PTT line exclusivity, refusal of CAT PTT and an unauthorized controller peer, hourly caps, and maximum key time. This is local evidence for claims 2.1, 2.3 and 2.5. No real devices were opened.

### Claim 1.7 — retransmission on the isolated controller stand

The planned T1 ARQ phase reported a pass. The short-scratch retry used Core `a5011b912009762b6a065060db8d148402cb6995` and Web `e9d2c2d791d6a1ddca33f009414d862baf66a693` plus the worktree's WWV build path quoting change. The CMake quoting change affects only the later WWV phase. The command was:

```sh
TMPDIR="$scratch" timeout --kill-after=25s 900s python3 -u tools/agent_walk.py t1 --no-build \
  --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" \
  --summary-dir "$base/marscomap-t1-full-retry"
```

The runner emitted `controller stand ARQ case: PASS in 446 s (wall)`. The controller ARQ case in `tools/agent_walk.py:2773–2804` includes a forced dropped data frame, retransmission, and reassembled delivery. The overall T1 invocation was still running when this phase result was recorded.

### Short-scratch T1 retry conclusion

Run `20261210T085143Z` ended with wrapper exit 124 at the 900-second outer timeout. Its retained `last.txt` records an interrupted T1 run. The controller stand passed in 768 seconds, including the ARQ forced-drop check, both-way browser round trip, tested cross-service refusal, and simulated radio-front-end operations. Later phases were interrupted or not reached. Claim 1.7 has a documented passing phase and still needs a qualifying script exit under the audit plan.

The agent-walk fixture suite separately exited 0 with 60 tests. Greybeard-ale commit `67f8ef0a` records the WWV build path quoting fix. A focused AQC run was started to exercise claims 1.10 and 1.12 without repeating the already completed controller phase.

### Tiers and service-name fixtures

- Claim 4.2. At Web `382b0a80`, `GALE_CORE_SERVICES="$core/src/appliance-core/tests/fixtures/services" timeout 90s python3 -I tests/test_agent_walk_tiers.py` exited 0 with 118 tests in 7.875 seconds. These fixtures cover the modeled T2/T3 boundaries and preflight rules. No deployment occurred, and equivalence between T1 and actual station environments still requires evidence.
- Claim 6.2. At Web `67f8ef0a`, `timeout 120s python3 -I tests/test_no_service_names.py` exited 0 with 13 tests. The Web guard tracks a legacy baseline, so this result verifies the regression rule against new service literals. Core's separate no-service-names fixture and the service-table loader checks also passed earlier.

### Web component suite and path fix

At Web `67f8ef0a`, `npm test` exited 1 with 59 failures confined to the API-call guard file. The guard constructed a TypeScript source path from a URL pathname, leaving the space percent-encoded. Web commit `382b0a80` converts the file URL to a filesystem path. With Node 22.23.5 and npm 10.9.9:

- `timeout 150s npm test -- src/core/calls.guard.test.ts` exited 0 with all 185 focused checks passing.
- `timeout 180s npm test` exited 0 with **1,582 tests in 86 files** passing in 62.17 seconds.

These component and static guard results support the operator/API claims. Physical kiosk startup and the full end-to-end walk require their own runs.

### AQC and follow-on focused runner

At Web `67f8ef0a` and Core `a5011b9`, `agent_walk.py t1 --aqc --no-build` reported passing AQC and follow-on checks in both follow-on directions. The AQC phase passed in 197 seconds. The command then fell through to the full controller run despite the documented focused flag. The audit stopped its own simulated run after detecting the fallthrough. It exited 3. Claims 1.10 and 1.12 therefore have passing phase evidence only from that attempt.

Web `8f528edc` returns after the dedicated AQC phase and adds a routing regression test. `python3 -m unittest discover -s tests -p test_agent_walk_run.py -k aqc_flag` exited 0. The corrected focused bench was started with the same Core binary and service fixtures.

### Claims 1.10 and 1.12 — corrected focused AQC run

PASS on the simulated stand. Run `20261210T091246Z` used Web `8f528edc35f72eefa299231ab649211add9d9818`, Core `a5011b912009762b6a065060db8d148402cb6995`, and modem key `7ce18a8261aa1632`.

```sh
TMPDIR="$scratch" timeout --kill-after=25s 330s python3 -u tools/agent_walk.py t1 --aqc --no-build \
  --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" \
  --summary-dir "$base/marscomap-t1-aqc-fixed"
```

Exit 0 in 200 seconds. The test ran baseline 2G, enabled AQC in a service table, verified AQC resource agreement, and released the link. In each follow-on direction, both ends moved to the follow-on channel, delivered a message and its receipt there, and returned to the calling channel. The summary verifies stand teardown.

### Claim 4.3 — deploy fixtures

At Web `2c7003b0`, `timeout 120s python3 -I tests/test_fresh_station.py` exited 0 with 219 tests, and `timeout 120s python3 -I tests/test_deploy_station.py` exited 0 with 154 tests. These fixture results cover fresh-deploy decisions and manifest handling. No station deployment occurred.

A dedicated T1 ARQ mode, Web `2c7003b0`, now runs only the established controller round trip and ALE/ARQ phases. Its dispatch regression passed and the simulated ARQ run is live.

### Claim 4.4 — 60-second EMCON grant-read cap

Web `d3a8f26c` adds a fixture that injects a timeout in the EMCON grant reader. It asserts one attempt, a 60-second subprocess timeout, and a failed read even when the subprocess raises. `timeout 60s python3 -I tests/test_emcon_leg.py` exited 0 with all 26 tests passing. This verifies one production wait. The plan's harness-wide claim remains open.

The separate stage-1 harness fixture at Web `d3a8f26c`, `timeout 60s python3 -I tests/test_run_all_harness.py`, exited 0 with 15 tests. It checks that a regression against the stored baseline causes a failing exit and that mismatched input checksums are refused. This adds an exit-code regression check for claim 4.1.

### Kiosk relay, service LQA and dummy-load interlock fixtures

At Web `d3a8f26c`, all three local fixture commands exited 0:

| Claim | Command | Scope |
| --- | --- | --- |
| 3.1 | `timeout 120s python3 -I tests/test_kiosk_walk.py` | 32 passes. Relay and launcher walk mode with a fake browser. Physical startup from power-on was not exercised. |
| 1.13 | `timeout 120s python3 -I tests/test_lqa_service_leg.py` | 16 passes. Per-service storage and reporting with a fixture LQA database. Polling and channel ranking require their own check. |
| 2.8 | `timeout 120s python3 -I tests/test_air_steps_leg.py` | 15 passes. Simulated station-step checks include dummy-load refusal. Real loads and transmissions remain part of the station check. |

### Claim 2.16 — behavior without the primary store mount

At Web `d3a8f26c`, `timeout 90s python3 -I -m unittest discover -s tests -p test_ale_scan_gangleri.py -k StationEngine` exited 0 with six passing tests. `StationEngine.test_store_not_mounted` injects a failed mount check and proves the actual launcher invokes its engine fixture with `--captures local/fallback/captures`. The launcher exits successfully. Claim **FAIL** if “its data store” means the configured primary mount. The behavior with no writable fallback at all is a distinct case and this run did not exercise it.

### Claim 1.7 — completed focused T1 controller ARQ run

PASS. Run `20261210T091357Z`, Web `2c7003b033c4ba4e1b5cabadc900b3c94e08ffb8`, Core `a5011b912009762b6a065060db8d148402cb6995`, modem key `7ce18a8261aa1632`.

```sh
TMPDIR="$scratch" timeout --kill-after=25s 1000s python3 -u tools/agent_walk.py t1 --arq --no-build \
  --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" \
  --summary-dir "$base/marscomap-t1-arq"
```

Exit 0 in 830 seconds. The retained summary names the forced-drop case as passing. The test deliberately loses a data frame, verifies retransmission and reassembly, and reads the delivered result through the Core and browser. The controller stand completed and cleaned up.

### Selected Web browser suite

At Web `d3a8f26c`, the following command exited 0 with 52 tests in about two minutes, in a detached worktree with its own Web build:

```sh
timeout 420s npm run test:e2e -- e2e/walk.spec.ts e2e/confirm.spec.ts e2e/emcon.spec.ts \
  e2e/duty-log.spec.ts e2e/monthly-report.spec.ts e2e/chat-plain.spec.ts
```

- **3.3:** All four browser profiles reported five keystrokes beyond the message text. The harness opens the browser with a stub Core and verifies a queued send. It does not establish physical power-on or a real operator's behavior.
- **3.4:** Browser task records were produced for the new profiles, but marked partial. In the STE record, task g stopped while the other seven task rows completed.
- **3.7:** The confirmation fixture accepts a trusted keyboard y and refuses synthetic y or a click. The separate stand round trip verifies the service, channel and ID shown for its covered send paths.
- **2.6, 3.8:** EMCON, plain chat, duty log and monthly report browser fixtures passed. These are separate from the station and cross-radio workflow requirements.

### WWV retry status

The focused WWV run `20261210T092535Z` passed the scanner build and exited 1 when its replay test produced no clock fix. Inspection found the scanner passed an unquoted WWV executable path to its shell when the worktree has spaces. Web `968862b4` quotes the executable, anchor and log paths. A new focused replay run is live.

### Claim 2.14 — corrected WWV bench replay

PASS for the focused T1 replay. Run `20261210T092917Z` used Web `968862b424ead002b920fe06a4580b89dcb6ce6b`, Core `a5011b912009762b6a065060db8d148402cb6995`, and modem key `7ce18a8261aa1632`. `TMPDIR="$scratch" timeout --kill-after=25s 210s python3 -u tools/agent_walk.py t1 --wwv-clock --no-build --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" --summary-dir "$base/marscomap-t1-wwv-fixed"` exited 0 in 44 seconds. The replay reported a confirmed fix, clock source `wwv`, and one WWV block. Actual reception and current configuration at both stations still require their pinned station record.

### Core contract, service routing and second client checks

At Core `a5011b912009762b6a065060db8d148402cb6995`, the following command exited 0 with three passes in 12.46 seconds:

```sh
cmake --build "$build" --target test_worlds test_codress test_core_api -j 4
ctest --test-dir "$build" -R '^test_(worlds|codress|core_api)$' --output-on-failure --no-tests=error --timeout 60
```

`test_worlds` covers explicit cross-service refusals, automatic paths and plaintext codress refusal. `test_codress` covers synthetic appliance-to-appliance encrypted round trips. `test_core_api` validates the API contract against real Core replies over its fixture. This evidence supports claims 2.4, 6.1 and 6.9. It establishes no cipher-source provenance.

**3.2 — PASS for the second-client check.** A Python smoke script started the same Core binary in temporary storage on a loopback API port and invoked `appliance-cli --port "$port" api status`, `api services_list`, and `api list`. Each exited 0 with an OK JSON response. The initial blank-instance attempt refused `services_list`; the successful run set an explicit synthetic station ID with `--station` and loaded the Core's service fixtures. It used an unused local Appendix A port and sent no traffic. The screen's dependency boundary still requires its own source coverage.

### Claim 1.13 — focused polling and LQA channel selection

PASS on T1. Run `20261210T093008Z` used Web `509aa5546af518e666418256ad248c3354fdffb1` and Core `a5011b912009762b6a065060db8d148402cb6995`. `TMPDIR="$scratch" timeout --kill-after=25s 420s python3 -u tools/agent_walk.py t1 --lqa --no-build --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" --summary-dir "$base/marscomap-t1-lqa"` exited 0 in 237 seconds. Both Core instances advertised polling and selection. The stand polled both directions, ranked a stronger measurement above a newer weaker one, and called on the higher-ranked channel. Both stand units stopped. This resolves the evaluation's original no-evidence entry for the isolated bench. No current station result was inferred.

### Claim 1.21 and 6.11 — forwarding coverage and remaining stand gap

Core `a5011b912009762b6a065060db8d148402cb6995` has an existing three-Core forwarding fixture. The earlier passing `test_route_next` run exercised three Core instances sharing an in-process modem (`tests/test_route_next.cpp:116–134`), automatic forwarding and gateway fallback (`:146–179`). The fixture verifies delivery to the destination Core after the first candidate does not answer. It does not exercise the ACP 193 ground-routing request or a three-node ALE/controller stand. Web `e816ba91`, `tools/standing_leg.py:50`, explicitly excludes the third-station relay from its two-node walk.

At the same Core revision, `ctest --test-dir "$build" -R '^test_(bbs|receipt_back|qsl_any)$' --output-on-failure --no-tests=error --timeout 60` exited 0 with three passes in 24.21 seconds. This adds Core fixture evidence for automatic message handling and receipt correlation. It does not close the three-controller requirement.

The authorized ACP 193(A), paragraphs 105 and 113, defines interoperability for the ground-routing request from a mobile HF user to a compatible ground station. Paragraph 105 leaves the ground station's routing implementation outside the publication's scope. The three-Core forwarding fixture therefore supplies no ACP 193 request evidence. Claim 1.21 needs a request/response test for the named protocol and a separate end-to-end check of forwarding on the controller stand.

### Claim 2.6 — focused EMCON run

PASS on T1. Run `20261210T093430Z` used Web `e816ba91`, Core `a5011b912009762b6a065060db8d148402cb6995`, modem key `7ce18a8261aa1632`. `TMPDIR="$scratch" timeout --kill-after=25s 420s python3 -u tools/agent_walk.py t1 --emcon --no-build --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" --summary-dir "$base/marscomap-t1-emcon"` exited 0 in 211 seconds. Both simulated endpoint architectures revoked all applicable grants on EMCON ON. EMCON OFF restored no grant, and teardown verified all owned units stopped. This adds a qualifying bench run to the prior pinned station record.

### Radio front end, scanner retune and lag checks

At Web `46455d7d9e5b84ede631caf9068e1d10e7d8b0ee`, all three offline replay or simulated-device commands exited 0:

- `timeout 110s python3 -I tests/test_radio_frontend.py`: 37 passes. Combined with the earlier radio-driver suite's forbidden-byte insertion checks, this supports the guarded driver paths in claim 2.2. It does not establish coverage of every hardware route.
- `timeout 110s python3 -I tests/scan_retune_test.py "$PWD/build/ale-scan"`: passed retune recovery, exhaustion, and stop during backoff.
- `GALE_ALE_SCAN="$PWD/build/ale-scan" timeout 110s python3 -I tests/test_scanner_lag.py`: one pass, with fresh lag published from replay.

The two scanner tests support claim 2.9's retune and lag behavior. The reply window itself is covered separately by the earlier T1 ALE and pinned station evidence.

### Claim 1.14 — acceptance criteria from the authorized standard

MIL-STD-188-141B Appendix A §§A.5.5.4.3–A.5.5.4.5 define distinct star-group, AllCall and AnyCall procedures. A star-group test must include an addressed member and an outside station and verify membership-based behavior. An AllCall test must verify receiver listening behavior with no response. An AnyCall test must exercise its distinct response behavior. A Core change that merely accepts the special address syntax cannot satisfy these checks. The inspected Core API rejects the addresses and the controller transmit branch at Web `46455d7d`, `tools/gale_rx.py:5309,5346`, describes an individual-address call. The planned controller acceptance test remains open under public issue #75.

### Claim 6.4 — priority arbitration fixture

At Web `46455d7d`, `timeout 90s python3 -I -m unittest discover -s tests -p test_gale_rx.py -k claims_in_priority_order -k tune_never_uses_a_claim -k a_claim_is_never_released` exited 0. The controller fixture shows pending claims sorted by table priority, an existing claim protected from preemption, and the higher-ranked pending claim granted on release. This verifies controller radio-claim arbitration. It leaves simultaneous link establishment ordering open at the full controller stand.

### Claims 1.3 and 1.4 — 110D internal modem round trip

At Web `46455d7d9e5b84ede631caf9068e1d10e7d8b0ee`, modem build key `7ce18a8261aa1632`, `ctest --test-dir "$modem_build" -R '^appd_interop_quick$' --output-on-failure --no-tests=error` exited 0 in 4.59 seconds. Its report records 19/19 exact-message checks across the short-interleaver waveform IDs and variants at one sample rate. The transmitter and receiver were both this project's binaries. This does not establish cross-vendor interoperability, station-to-station 110D operation, or the full receiver condition matrix.

### Claims 5.10 and 6.12 — Ground Zero controller stand

PASS for the planned simulated Ground Zero workflow. Run `20261210T093802Z` used Web `46455d7d9e5b84ede631caf9068e1d10e7d8b0ee`, Core `a5011b912009762b6a065060db8d148402cb6995`, and modem key `7ce18a8261aa1632`. `TMPDIR="$scratch" timeout --kill-after=25s 480s python3 -u tools/agent_walk.py t1 --groundzero --no-build --core "$build/appliance-core" --services-from "$core/src/appliance-core/tests/fixtures/services" --summary-dir "$base/marscomap-t1-groundzero"` exited 0 in 475 seconds.

Both instances took turns as member and keymaster. The four legs covered simulated over-the-air and USB delivery, card exchange, fingerprint checks, keymaster acceptance, a synthetic encrypted round trip, and fingerprint-verified restoration of each pre-test identity. This proves the controller-stand scenario through the line API. It does not prove a physical rebuild and first-start USB load or the full operator forms experience.

### Claim 1.16 — Codec2 700C kiosk and loss recovery

PASS. Web `46455d7d9e5b84ede631caf9068e1d10e7d8b0ee`, Core `a5011b912009762b6a065060db8d148402cb6995`, modem key `7ce18a8261aa1632`. The vendored Codec2 command-line encoder and decoder were built from Web's `third_party/m110-modem/extern/codec2` tree. The source WAV was generated by `python3 -I tests/make_speech_wav.py "$scratch/source.wav"`.

```sh
GALE_C2ENC="$codec_build/src/c2enc" GALE_C2DEC="$codec_build/src/c2dec" TMPDIR="$scratch" \
  timeout 480s python3 -u -B tests/voice_stand_test.py --core "$build/appliance-core" \
  --modem-bin "$modem_bin" --web-root apps/gale-web/dist --kiosk apps/gale-web \
  --source "$scratch/source.wav" --decoder "$codec_build/src/c2dec" --loss
```

The local stand script exited 0. The kiosk delivered a clip and played decoded speech in both directions. Received PCM matched the direct decode. The run also passed bidirectional dropped-burst recovery. No station was accessed.

### Claim 1.15 — latest station voice step retains a failed direction

Saga `20261210T083722Z-6.log` records manifest verification for both endpoints at lines 220 and 222, Web `1360fd3553368cd3ec0ccae092694fc7133c2492`, Core `a5011b912009762b6a065060db8d148402cb6995`. Line 654 classifies missing decoded speech in one MELPe 2400 direction as a known link-quality failure under #190. Lines 681–686 record playback in the reverse direction, with differing clip bytes reported. Line 687 reports overall voice-step exit 0. Claim 1.15 remains **FAIL** because the audit plan requires both directions to pass without a waiver. The rest of this Choice 6 log had no final summary when inspected.

### Claim 4.5 — text-only walk captures

The roadmap's November 29 ruling (Web `2a1ea777`, `ROADMAP.md:1864–1875`) also forbids screenshots saved alongside a text-based acceptance walk. The round-trip harness violated that rule through explicit Playwright PNG capture and automatic failure screenshots. Web `4de63474` removes both, disables screenshots in failure traces, and keeps the text and DOM captures. The explicit documentation photography workflow is outside this walk.

On a local loopback pair at Core `a5011b9`, `npx playwright test -c playwright.roundtrip.config.ts --grep 'a failing step captures both stations as text and DOM without images' --output "$results/playwright"` exited 0. The induced failure stopped the walk, left two text and two DOM files, and a recursive PNG check in the isolated output directory found none. PASS for the corrected round-trip capture path. Its captured screen text and Core replies remain available for diagnosis.

### Claim 1.1 — current simulated payload modes

At Web `4de634749c1b209429c8f9be101adc5743fd8dc5`, Core `a5011b912009762b6a065060db8d148402cb6995` and modem key `7ce18a8261aa1632`, `agent_walk.py t1 --payload-modes --no-build` exited 0 in 104 seconds (run `20261210T094939Z`). The self-receive controller check ran every configured Compose payload mode. `apps/gale-web/e2e-roundtrip/payload-modes.spec.ts:44–47` requires both 75S and 75L before testing the mode list. This adds a current bench pass. It does not change which station tips were verified.

### Claim 3.6 — GUIDE coverage failure

At Web `32bd5cb542a237b6de35e4ede608319a5b9594c6`, `GALE_GUIDE_COVERAGE=1 timeout 60s npm test -- src/screens/guide/pages.test.ts` exited 1. The opt-in check maps the registered UI features and routes, first-run mapping, and each listed form to the result of `guide_help`. Ten of 47 routes fell back with `found: false`, including NET, DUTY, MONTHLY, CHAT, RX-LOG, FORMS, and the handout-load form. This is a **FAIL** for the all-features-have-guide coverage claim. Ordinary guide tests exited 0 with five passing and the explicit release audit skipped by default. The route inventory does not certify non-UI features.

### Claim 1.1 — newer pinned station payload result

Saga Choice 6 log `20261210T083722Z-6.log`, Web `1360fd3553368cd3ec0ccae092694fc7133c2492` and Core `a5011b912009762b6a065060db8d148402cb6995` (manifest checks at 220 and 222), records PASS for 75S and 75L in both directions (721–722, 727–728), and the payload-mode step exits 0 (730). This is a passing station payload step. The complete Choice 6 run had not yet posted a final summary at the time of review.

### GUIDE coverage follow-up

Core `b83547e` adds pages for NET, DUTY, MONTHLY, and CHAT. Web `b02046e3` synchronizes those four pages. `node scripts/core-guide.mjs check "$core"` exited 0 and confirmed identical page copies. At the new Core revision, `ctest --test-dir "$build" -R '^test_guide$' --output-on-failure --no-tests=error --timeout 60` exited 0. The Web opt-in coverage audit still exits 1, reduced from ten missing routes to six: RX-LOG, FORMS, FORM-HANDOUT_LOAD, HELP, NO-DATA, and GUIDE. Claim 3.6 remains FAIL until the gaps in the checked inventory are resolved.
