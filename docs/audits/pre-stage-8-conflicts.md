# Pre-stage-8 contradictions and over-claims

Static review of the 20 contradictions and 13 claims beyond the evidence in the evaluation list, greybeard-ale `2a1ea777e1e75a9089295ae645ae6c9e33af3244`. Roadmap and accompanying documentation citations refer to the list's greybeard-ale baseline `f9f9633d597a8fbdff343726b019d4c5dacd70c2`. Core citations refer to the list's baseline `936526633f9771f856cb1cb4fa19bdf9b68b6d55`. Roadmap entries establish what was recorded or planned. Bench execution and station access were unavailable under the independent audit instructions. Public page snapshots, private briefs, the Dec 9 web update, exact historical run logs, and normative texts were not independently checked here. References to those sources below describe gaps in the evaluation list's evidence.

## Contradictions

| # | Items | Static assessment and evidence limit |
| --- | --- | --- |
| 1 | 1.11 | README:15 and ROADMAP:81–82 conflict on their face. The roadmap records a two-way single-channel 3G ALE run. Exact decode coverage needs its artifacts. |
| 2 | 1.15, 5.2 | README:17 excludes the code. ROADMAP:816 describes intended inclusion in the application. Application distribution and public source distribution have different scopes. Release contents and authority need separate evidence. |
| 3 | 1.15 | ROADMAP:75–79 and :103–105 describe different landings. An earlier red waived by Alex can coexist with two later failures. Both entries retain the red for their respective runs. |
| 4 | 1.4 | ROADMAP:37 records a green choice 6 for specified revisions. The run artifact and its assertions are needed to determine whether it exercised two-way external interoperability. The site's earlier status needs its dated snapshot. |
| 5 | 1.3 | ROADMAP:752 states a waveform SNR criterion. Resolve the reported 2-of-10 result against the exact waveform, input condition and test revision. The cited criterion is insufficient to recover that run. |
| 6 | 1.6 | The list reports a pass badge and a statement that the receiver was outside the send path on the same Proofs page. Full two-station evidence requires a matched run and a definition of what the badge covered. |
| 7 | 1.8 | ROADMAP:215 describes non-ARQ local keying. ROADMAP:742 and :753–755 describe ARQ delivery semantics. Core `src/appliance-core/docs/api.md:3263` specifies delivery to the far SIS client. Resolve by verifying the mode and confirm handling at the core/controller boundary. |
| 8 | 1.18 | Core `src/appliance-core/src/acp126.h:1–4,39` retains the unavailable-edition note. `src/appliance-core/src/compose.cpp:306–318` cites ACP 126(C), and ROADMAP:393 records it on file. Availability and the basis of a specific formatter need distinct provenance. |
| 9 | 1.22 | ROADMAP:39 and :43 explicitly hold #111 and Mercury. An unqualified no-deferrals statement conflicts with these entries. |
| 10 | 2.7 | An absent field in a test service table and an ID requirement may coexist if an operator or another path supplies the ID. The list's sources do not establish emission or schedule. |
| 11 | 2.12 | ROADMAP:1021–1022 leaves one tuner path open. The reported device exercise needs a keyed tune result with the tuner, test scope and revision identified. |
| 12 | 2.10 | ROADMAP:89–93 records choice 10 green and explicitly leaves the done-when open. A tested feature can still have open acceptance conditions. |
| 13 | 2.14 | ROADMAP:41 calls for integration and :901 puts the feature after the roadmap. Station enablement, appliance-wide integration and site wording need separate evidence. |
| 14 | 2.15 | ROADMAP:40 calls for live proof. The evaluated claim needs the cited live record and a dated site snapshot to reconcile the two accounts. |
| 15 | 2.19 | ROADMAP:816 says installation never needs internet access. The site's minimum and the distinction between download and installation need the exact wording and a clean offline install record. |
| 16 | 3.9 | ROADMAP:73–74 records closure and a green harness, while :780 names Alex keying each offered waveform. Verify an operator record covering the actor, workflow and waveforms. |
| 17 | 5.4 | ROADMAP:813 specifies allow-listing. `docs/public-sync.md:17–23,37–44` describes an exclusion-based snapshot and different disclosure instructions. Release approval needs an authoritative current rule and export inventory. |
| 18 | 2.13, 5.9 | ROADMAP:46–49 limits Stage 8 to the current Yaesu families and lists a conditional Icom addition. A larger release support list needs an applicable ruling and real-device coverage. |
| 19 | 5.14 | ROADMAP:419 sets a brief update rule. Verify dated briefing and proof snapshots against the stage completion dates in :75–84. |
| 20 | 6.10 | ROADMAP:388 calls the adviser material the source of per-radio knowledge. :1023–1027 records the white-room restriction and the conflict. Resolve by checking the applicable ruling and permitted provenance, without accessing the excluded material. |

## Claims beyond the evidence

| # | Items | What the cited evidence can establish | Evidence still required |
| --- | --- | --- | --- |
| 1 | 1.2 | The list records four results against six descriptive targets. ROADMAP:741,751 states the engineering goal. | Authorized applicable standard and results covering its criteria. |
| 2 | 1.4 | The list reports comparison to outside recordings and ROADMAP:37 records a green landing. | Matched run with outside equipment actually receiving the appliance transmission and two-way operation. |
| 3 | 1.6 | The list reports simulation and recording decodes. | A two-station run with the receiver in the exercised path. |
| 4 | 1.10, 1.12 | The list reports simulated coverage. ROADMAP:36 records a green landing. | Mode-specific run logs and coverage showing AQC-ALE and follow-on channel operation on both stations. |
| 5 | 1.20 | Core `src/appliance-core/src/acp127.cpp:110` cites the ACP 117 series. | The authorized requirement and a traced implementation or validation of the claimed behavior. |
| 6 | 2.10 | ROADMAP:89–93 records choice 10 green and lists two outstanding conditions. | Evidence covering the false notice after fresh deployment and baseline adaptation. |
| 7 | 2.12 | The list reports a development exercise. ROADMAP:1021–1022 records an open tuner path. | Recorded keyed tune with the claimed tuner and pass criteria. |
| 8 | 2.13 | The list reports simulated family support. ROADMAP:46–49 restricts the Stage 8 offer. | Real-device and workflow coverage for each claimed supported family. |
| 9 | 3.5 | ROADMAP:35 records STE as a second language sheet. The list limits coverage to screens. | Inventory and walkthrough of translated operator-visible screen, core and guide text. |
| 10 | 4.7 | The list and ROADMAP cite selected landing outcomes. ROADMAP:103–105 also records two failed runs on one landing. | A complete landing-to-run index and corresponding logs. |
| 11 | 1.1 | ROADMAP:751,780 specifies relevant payload modes. The list lacks the matching completed station walk. | Both modes and both directions where claimed, with recorded payload content checks and revisions. |
| 12 | 1.22 | ROADMAP:39,43 records two held items. | On that baseline the unrestricted statement is contradicted. A later statement needs a later governing record. |
| 13 | 5.6 | The list reports a QEMU rehearsal. ROADMAP:810–818 requires a finished clean-box installation and rollback rehearsal. | A real-device record for the image and revisions claimed. |

## December 10 public-page recheck

- **C9 and O12 still disagree with the roadmap.** The public roadmap's Next and How the rest lands sections say nothing is deferred. The repo roadmap at `2a1ea777`, lines 39 and 43, explicitly holds the tuner item and Mercury. [Public roadmap](https://marscom.app/roadmap)
- **C15 needs an explicit scope distinction.** The public Devices page lists an internet connection under what a person needs to try the device. A factory-image offline installation is a separate claim. The Devices page needs to identify which install workflow the connection requirement applies to. The hardware offline result is still open. [Public Devices page](https://marscom.app/devices)
- **C13 needs versioned wording.** The public proofs describe recorded WWV fixes. The focused T1 replay now also passed. The site results and replay do not establish that the same WWV configuration is active at both stations at a pinned current tip. [Public proofs](https://marscom.app/skywaves)
