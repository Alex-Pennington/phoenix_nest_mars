# Requirements traceability

Required baseline is [the static audit](mars-procedural-compliance.md) and [its findings register](mars-procedural-findings-register.md) at `a52c733da4831b345c7a979df29d1d151397e9fb`. Citations and affected functions are carried into [WORK_PACKAGES.md](WORK_PACKAGES.md). **Normative** below means the cited provision under its stated applicability, not a claim of national adoption beyond the audit. **Engineering** identifies a project defect or an acceptance safeguard.

| Findings | Requirement basis and disposition | Package | Evidence to close |
|---|---|---|---|
| RC-06/07 | Engineering. ACP 121(I) §§379, 382–386 and ACP 127(G) §206 inform receipt/delivery distinctions. Prevent false delivery presentation without changing justified hop suppression. | WP-01 | V01/V02 |
| RC-E01 | Engineering. No prescribed database algorithm. Remove association with untransmitted rows and expose ambiguity. | WP-02 | V03 |
| SIS-01 | Normative. STANAG 5066 V1.0.2 Annex A §A.1, printed pp. 7–8 and 24. Remove local result semantics from standard confirm after owner ruling or document a retained departure. | WP-03 | V04/V05/V11 as applicable |
| MF-02/03, PQ-05, RR-03 | Normative for originator-assigned dual precedence in applicable tape relay. ACP 127(G) §152(a)–(e). | WP-04 | V06/V07 |
| MF-07 | Normative for dual-precedence ACP 126 plaindress. ACP 126(C) §§407–408(a)(1)–(2). | WP-04 | V06/V07 |
| ALE-01 | Normative for the 2G ALE quality display. MIL-STD-188-141B A.4.1.5. A.5.4.2.2 is related LQA encoding context. | WP-05 | V08 |
| MI-E01 | Engineering. Consistent repeat count without changing message deduplication. | WP-06 | V09 |
| Outstanding candidate IDs below | Applicability investigation. No new violation asserted from incomplete evidence. | WP-07 | V10 |
| All listed items | Verification discipline, roadmap §4.1. Verified evidence remains within its proof tier. | WP-08 | V00–V11 |

## WP-07 applicability register

Editions are ACP 127(G) Nov 1988, ACP 126(C) May 1989 and ACP 121(I) Oct 2010.

| Subject and candidate IDs | Verified scope | Evidence or decision still required |
|---|---|---|
| Transmission ID, MF-04 and MI-01/02 | ACP 127 §§129, 131, 202. Configured heading carries channel sequence. The blank profile emits the start token alone as owner-documented in roadmap §1.1. | Enumerate actual exposed circuit profiles. Owner decides where tape-relay TI is required and where the documented departure remains approved. Verify the applicable national supplement from the authorized register before relying on it. |
| DTG and filing time, MI-03–06 | ACP 127 §§113, 129, 202. Normal sends write a four-digit year and use local UTC. Existing DTG/calendar/parser differences are engineering observations. | National profile choosing release or hand-in provenance, authority for any filing-time variant and an agreed input-validation table. SOURCE NEEDED: MARS manual for any local-specific requirement. |
| Serial continuity and recovery, MI-01/02 | ACP 127 §§129, 131, 202. Core persists wrapping counters by channel/station scope. | Exact circuit ownership and numbering scope, expected wrap, restart/restore snapshot and concurrent allocation contract. No deployment or recovery rehearsal in this assignment. |
| FLASH function, MF-05/06 | ACP 127 §151(a)–(b). Repeated routing precedence is evidenced. Bell absent from inspected line-2 formatter. | Determine applicable tape-relay equipment and encoding boundary, authorized receipt exception and any explicit profile departure. Offline bytes alone cannot prove an audible bell. |
| Interruption, PQ-01–04 | ACP 127 §151(b)–(e). Selection before dispatch evidenced. Busy core defers selection. | Actual circuit mode, permitted interruption path, definitions for longer/extra-long, FLASH delay procedure where automatic interruption is absent, and controller-side timing evidence under authorized scope. |
| Formal acknowledgement, RC-01–05/08 | ACP 121 §§379–386, ACP 126 §§319–320. QSL, GENADMIN and AKNLDG are distinct paths. | Exact national template authorization and authorized acknowledgement workflow. Require evidence of addressee role, message reference and understanding distinct from link or hop receipt. |
| Corrections and repetitions, CC-03 | ACP 127 §211, ACP 126 §§312–314, ACP 121 §§390–391. Local corrected copy and retransmit are evidenced. | Supported tape/keyboard/buffered profiles, releasing authority and original reference, operator repeat workflow, and responsibility to recover/forward corrections for traffic sent subject to correction. |
| Verification exchanges, CC family | ACP 126 §315 and ACP 121 §391(c). BBS VER returns software version. | Supported addressee-to-originator workflow including reference, authority and response evidence. SOURCE NEEDED: MARS manual for local procedure. |
| Cancellation authority, CC-01/02/04 | ACP 126 §§316–317, ACP 121 §§388–389, ACP 127 §211(b)(1). Queue cancellation is local. | Actual active-keyboard profile and an authorized originator workflow after receipt. Explicit distinction between interrupting a transmission and cancelling a message. |
| Relay delivery responsibility, RR-01/02, RC-08 | ACP 127 §§204, 206, examples §§215–216. Direct fan-out and BBS alternate hops are distinct. | Validated routing indicators and service-scoped responsibilities, national profile, and evidence per recipient or authorized covering relay. Roadmap Stage 5 names ACP 193(A), absent from the authorized register. Obtain authorization before relying on it. |

The ACP 124(D), ACP 125(G) and ACP 131(F) files are registered, but no new applicability conclusion is based on them. An exact edition/profile verification is required before adding requirements from them. MIL-STD-188-110A, 110D Appendix A, STANAG 4415 and applicable JITC materials remain evidence requests where needed. The available 110B edition does not substitute for them.
