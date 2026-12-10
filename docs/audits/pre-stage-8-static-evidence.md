# Pre-Stage-8 evaluation — supplementary source evidence

This review uses Core `a5011b912009762b6a065060db8d148402cb6995` and Web `7666153cda17b471a27f417d550bc43ab271cbfb`, as fetched under `origin/feat/appliance-core` and `origin/main`. The canonical claim wording is in greybeard-ale `2a1ea777:docs/evaluation/pre-stage-8-evaluation-list.md`. This supplement follows the 16 priority entries in the separate findings file. `Core` means phoenix_nest_mars. `Web` means greybeard-ale, with implementation inspection limited to `apps/gale-web` and its operator presentation of core state. References to `ROADMAP.md` are planning context only. No script, station, stand or transmission was authorized. The table notes the evidence inspected or the specific evidence dependency for each remaining entry.

| ID | Static finding or evidence dependency |
| --- | --- |
| 1.1 | Transmit and receive proof for both payload modes requires per-mode modem results and endpoint logs. Those are outside the authorized Web and Core inspection. |
| 1.2 | A pass against the actual 4415 criteria requires authorized edition and paragraph access, the corresponding waveform checks and results. No normative finding made. |
| 1.3 | Decoding reference material across waveform IDs and passing the Poor-channel condition are distinct checks. Need per-waveform raw results and an authorized edition for the channel criterion. |
| 1.4 | Interoperability requires independent receiver and transmitter evidence plus the exact recorded run. The radio/modem source and station logs were excluded. |
| 1.5 | LAN framing and waveform coverage require the modem-side Appendix A implementation, its conformance cases and live wiring evidence. Core message delivery alone cannot establish the LAN interface's conformance. |
| 1.6 | Receiver proof needs independently labeled recordings and scored results. Station-path coverage separately needs a run through that path. Neither was inspected. |
| 1.7 | Core `src/appliance-core/src/gale_key.cpp:1620` consumes a confirmation as delivery. The modem/node data and retransmission trace in a lost-frame run are required for the full ARQ claim. |
| 1.8 | **Fixed 2048-byte limit fails by static evidence.** Core `src/appliance-core/docs/api.md:3336,3367–3372` describes service-scoped sockets and negotiated MTU. `src/appliance-core/src/s5066_client.h:167` sets the default to 2048. `src/appliance-core/tests/test_sis_controller.cpp:1129–1163` defines both a 4096-byte negotiation accepting a larger frame and a 2048-byte negotiation rejecting it. `src/appliance-core/src/s5066_client.cpp:629` decodes the SIS confirm and `src/appliance-core/src/gale_key.cpp:1620` maps the confirmed ARQ outcome to delivered. |
| 1.9 | Core initiates and holds calls. Scanner timing, actual call/reply/link trace and the edition-specific reply window were outside this inspection. |
| 1.10 | Evidence of AQC selection and simulated frames cannot establish a two-station pass. Need a per-service config-to-controller trace and the authorized AQC mode run. |
| 1.11 | RLSU support and timing require the protocol implementation and a same-channel link trace. No station run was inspected. |
| 1.12 | Core `src/appliance-core/src/api_ale.cpp:155–157,214,229,236,256` validates, persists for confirmation, and forwards the follow-on intent. This proves request plumbing. It takes controller channel-transition and traffic evidence to prove actual use. |
| 1.15 | Codec and stream claims require an authorized voice-mode matrix and raw results, including the disputed 2400 case. Release entitlement is a separate evidence dependency. |
| 1.16 | A 700C result needs an end-to-end encode/decode run with its configured data-rate and radio path. No codec/driver run was inspected here. |
| 1.17 | Core `src/appliance-core/src/acp127.cpp:184–190,373–381` shows rendering/parsing checks for routing fields. Full ACP 127 with US SUP-1 requires authorized edition-specific cross-reference and format/operation coverage. |
| 1.18 | Core `src/appliance-core/src/acp126.cpp:23,55–58` uses RI validation in its form path. Need the authorized ACP 126 edition text and comparison of every form in scope. |
| 1.19 | Core `src/appliance-core/tests/test_sis_controller.cpp:1691–1705` tests outbox send state progressing on a simulated receipt. Web `apps/gale-web/e2e/chat-plain.spec.ts:50–86` tests chat read and send guard behavior on the dev interface. Neither tests independent MSC interop. |
| 1.23 | The claimed topology needs an architecture trace across controller, modem, station data and application. A layer's local tests establish only its local behavior. |
| 2.1 | Hardware line configuration and firmware/rig traces would establish physical PTT and absence of VOX across radios. UI/core state alone cannot observe radio wiring. |
| 2.2 | The all-byte property needs all controller send callers and bypass paths, plus an exhaustive guarded-output check. Controller code and bench outputs were excluded. |
| 2.3 | Core `src/appliance-core/src/api_ale.cpp:250–257` hands the ALE request to the controller. Coverage of all physical key/CAT paths needs integration and controller source inspection. |
| 2.4 | Core `src/appliance-core/src/route.cpp:35–37,60–77` rejects conflicted service values, invalid or inactive service and mismatched route service. A full crossing-test inventory per send path was not verified. |
| 2.5 | Core `src/appliance-core/src/gale_key.cpp:1362` identifies controller-side revocation as the mechanism. The accounting window, maximum-duration enforcement and exclusions need controller evidence. |
| 2.6 | Web `apps/gale-web/e2e/walk.spec.ts:250–275` defines an operator EMCON task. Core `src/appliance-core/src/gale_key.cpp:1362` describes controller-side grant revocation. Neither source establishes actual release of every held grant at a station. |
| 2.7 | Station transmission and sounding logs with timestamps and per-service policy are needed to resolve compliance. No station configuration or identity data inspected. |
| 2.8 | Dummy-load hookup and prevention of on-air radiation require physical setup and run records. A setup prompt alone cannot verify the RF path. |
| 2.9 | Need measured scanner cue and rig retune timestamps against the answer window. The allowed application evidence cannot establish hardware timing. |
| 2.10 | A CPU indicator check can prove notification behavior. Linking an indication to malware requires a separate validation that distinguishes representative benign load from malicious activity. No such result inspected. |
| 2.12 | Web `apps/gale-web/e2e/w3-tuner.spec.ts:39–116` explicitly tests simulator behavior and UI absence when the core lacks tuner calls. A keyed LDG tune needs the controller and actual tuner logs. |
| 2.13 | A real-radio support claim needs per-family rig traces and accepted configuration. UI support labels and simulated responses are partial evidence. |
| 2.14 | Web `apps/gale-web/src/screens/radio/Radio.tsx:71–83,238` presents WWV-related clock state. It does not establish a working time source or deployment on either station. |
| 2.15 | Core `src/appliance-core/tests/test_sis_controller.cpp:1612–1634,1696–1724` checks captured/controller reception records and incoming state in a fake-controller harness. Proving the recorded/live boundary needs decode worker and live topology logs. |
| 2.16 | Startup ordering and absent-store exit need a traced entrypoint with store-path failure injection and the outcome. Capability documentation alone cannot prove the failure mode. |
| 2.17 | GPS/PPS host and firmware timestamp synchronization need hardware or reference-clock traces. No clock or station test was allowed. |
| 2.18 | Power primitive verification requires provider behavior with an actual UPS or scoped simulator and the result. A UI capability field gives no provider evidence. |
| 2.19 | Air-gapped install needs an authorized clean install run with network absent and all first-boot prerequisites present. QEMU coverage, if available, should state its dependency and hardware scope. |
| 2.20 | Per-station characterization requires the result records for each submeasure, including the incomplete measures. No bench or station recordings inspected. |
| 2.21 | Receiver support and Pi timings need per-device results against the expected platform load. The operator presentation cannot establish hardware support. |
| 3.1 | Web `apps/gale-web/e2e/walk.spec.ts:37–59,117–144` tests browser flows using simulated startup. A real power-on sequence and inventory of exposed operator entry points are needed for the full claim. |
| 3.2 | Web `apps/gale-web/src/core/client.ts:56` instantiates the API socket client. `apps/gale-web/src/core/calls.guard.test.ts:651,735–736` includes transport bypass examples in its guard cases. A second implementation against the same interface was not tested in this review. |
| 3.4 | Web `apps/gale-web/e2e/walk.spec.ts:24–31,177–333` parameterizes profiles and test-language variants and contains task cases. Completion across merged phases and green results needs the exact phase and run records. |
| 3.5 | Web `apps/gale-web/e2e/walk.spec.ts:24–31` includes the STE variant on the new profile. Confirming full operator coverage requires the core text, all guide pages, and production language selection. |
| 3.7 | Web `apps/gale-web/e2e/confirm.spec.ts:29–110` tests trusted y, premature and synthetic key rejection, and route recheck. Full coverage needs each manual send route and exact confirmation fields. Automatic sends have their own scope. |
| 3.8 | Web `apps/gale-web/e2e/duty-log.spec.ts:12`, `apps/gale-web/e2e/monthly-report.spec.ts:11`, `apps/gale-web/e2e/chat-plain.spec.ts:50–86` and `apps/gale-web/e2e/confirm.spec.ts:134` define representative duty, report, chat and Practice cases. Full feature and radio-family usability needs a matrix run. |
| 3.9 | Only a dated acceptance record from Alex on each offered waveform can establish the person-specific assertion. An agent walk establishes a different condition. |
| 4.1 | Gate and exit semantics need authoritative menu/deploy source and exit-state assertions. Those tools are outside Web presentation scope. |
| 4.2 | The deployment/stand code and run records are required to compare tiers, physical topology and read-only preflight behavior. These were excluded. |
| 4.3 | Each deployment's exact invocation, initial state and manifest verification need deploy tooling and logs beyond authorized inspection. |
| 4.4 | A 60-second cap on some scripts does not establish all fail-fast paths. Need policy scope, subprocess timing and timeout propagation checks. |
| 4.5 | Web `apps/gale-web/e2e/walk.spec.ts:98–112,177–333` shows DOM, keypress and stub-call checks. A universal no-screenshot assertion requires reviewing all harness paths, including those outside Web. |
| 4.6 | Need an authorized JITC procedure edition and a paragraph-to-case matrix with results. No normative verification performed. |
| 4.7 | Count and provenance for each landing require the original choice 6 runs, reruns if applicable and exact refs. Commit summaries cannot reconstruct unlogged results. |
| 4.8 | Real-core or real-station execution needs its harness tier and run provenance attached per asserted result. No live run provenance inspected. |
| 5.1 | Requires authorized license review of the full Web repository and third-party components. The Web operator path cannot establish redistribution rights. |
| 5.4 | Need the public export manifest, history boundary and owner-approved sensitive-content review. Export scripts and release inventory are beyond this inspection. |
| 5.5 | Web `ROADMAP.md:813` assigns release decisions to Alex. A recorded owner decision per artifact is needed to prove the required authority was used. |
| 5.6 | Physical first boot from image and settings USB, then rollback, require an authorized real-device image run and its record. |
| 5.7 | No-settings startup requires a clean release when no USB is present; confirmation of public-default identity rules needs approved config metadata. No key material inspected. |
| 5.10 | A rebuilt box, actual backup restore and first-start import need an authorized hardware run and before/after card metadata. No member handouts reviewed. |
| 5.11 | Core `src/appliance-core/tests/test_groundzero.cpp:550,585–604,630–646` defines a four-year simulated elapsed-time path with an expired legacy state and new selection. Shipping/update policy and physical survivability require separate evidence. |
| 5.12 | Current product scope and official-status language require designated owner evidence and release content. A repo test cannot establish either institutional endorsement or its absence. |
| 5.13 | Alpha install and the outward-only tunnel require the allowed release path, fresh system and connection trace. No deployment run inspected. |
| 6.1 | Core `src/appliance-core/src/route.cpp:35–77` checks request and route service membership. Full claim also needs address entry, persistence and transmitting/receiving integration evidence for both services. |
| 6.2 | Core `src/appliance-core/src/route.cpp:63–68` resolves service membership from the service table. A third-service exercise through all supported entry points and a complete literal-name scan were outside this check. |
| 6.3 | Need deployment topology and a controller integration run with two radios. A Core request path cannot establish exclusive control of physical radios. |
| 6.4 | Need simultaneous eligible traffic of different priorities and observed order on a contended link. Neither an isolated priority field nor a document table establishes arbitration. |
| 6.5 | Requires CAT trace on actual radios and inspection of which settings come from operator rather than controller. Radio drivers excluded. |
| 6.6 | The roadmap's gap table is the reported artifact. Its completeness against applicable publication clauses needs the normative source comparison. |
| 6.7 | Requires approved image metadata, deployment tests and handling evidence. Restricted station data was excluded. |
| 6.8 | Dev-box exception requires authorized inspection of policy and applied station configuration. Only policy statements were available to this check. |
| 6.9 | Requires authorized provenance evidence plus a plaintext-service send-guard check. Cipher implementation, key files and MSC libraries were excluded. |
| 6.11 | Core `src/appliance-core/tests/test_route_next.cpp:204–256` checks next-hop receipt leg and requeue refusal. Station autonomy also needs concurrent answering, local service assertions and third-station routing evidence. |
| 6.12 | Core `src/appliance-core/tests/test_groundzero.cpp:363–364,413–448` defines separate import and keymaster refusal/acceptance. It does not supply a physical first-start operator walkthrough. |

Unless marked as a static failure above, each claim was untestable at its full requested scope on the authorized bench. No results were proved by execution.
