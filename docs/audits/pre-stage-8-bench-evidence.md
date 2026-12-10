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
