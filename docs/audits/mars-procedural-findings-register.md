# MARS procedural findings register

Revision and path keys are defined in the [source audit](mars-procedural-compliance.md). This register supersedes the preliminary classifications for audit purposes. Source observations describe verified behavior at the cited boundary. Procedural dispositions require the applicable publication text and an end-to-end path. No message procedure has a verified DONE disposition.

## Normative finding

| ID | Applicable requirement | Core and UI evidence | Disposition |
|---|---|---|---|
| ALE-01 | MIL-STD-188-141B, 1 March 1999, Appendix A §A.4.1.5, operator channel-quality display | C `station_view.cpp:983–984,3755` returns the measurement or null. U `screens/radio/Heard.tsx:48,85` and `screens/radio/common.ts:45–49` render dB or a dash. The same formatter is used in Contacts at U `screens/main/panels.ts:60–73`. | MISSING for those operator display paths. The operator does not receive the required 0–30 scale or 31 unknown marker there. |

## Source investigations

The paragraph numbers in the last column are cross-references carried from the checkpoint. They remain unverified until the authorized editions can be read.

| Checkpoint ID | Recheck and disposition at the inspected source boundary | Candidate reference |
|---|---|---|
| MF-01 | Separate TO, INFO and XMT output confirmed in C `acp127.cpp:235–248`. Normal compose calls the builder at C `compose.cpp:1818–1839`. | ACP 127(G) format lines 6–9 |
| MF-02, PQ-05, RR-03 | One stored/rendered precedence serves both headings and dispatch. The ordinary builder cannot emit separate action and information precedence from separate values. These IDs describe one representation limitation across composition, scheduling and relay. C `acp127.cpp:158–187,225–248`, `bbs.cpp:1075–1084,1108–1115`. | ACP 127(G) §152 |
| MF-03 | The strict parser accepts repeated single precedence and requires line-5 agreement. The operational parser consumes one leading precedence and keeps one value, with a warning for a recognized line-5 mismatch. Input tolerance does not establish dual-precedence semantics. C `acp127.cpp:367–376,419–423`, `received.cpp:275–284,328–343`. | ACP 127(G) §152 |
| MF-04 | Blank channel in automatic formatting emits the bare heading. The static test explicitly expects it. Applicability to the point-to-point and relay paths remains open. C `acp127.cpp:160–176`, `test_acp127.cpp:196–205`. | ACP 127(G) §202 |
| MF-05, MF-06 | The formatter repeats the selected single precedence character and has no FLASH bell branch in that line. Terminal and circuit applicability remains open. C `acp127.cpp:158,180–187`. | ACP 127(G) §151 |
| MF-07 | ACP 126 plaindress builder accepts one precedence and prints it once in the DTG line. C `acp126.cpp:63–87`, `compose.cpp:1857–1874`. | ACP 126(C) §§407–408 |
| MI-01, MI-02 | Channel and station serials are distinct, and the configured channel field uses three digits. The store persists wrapping counters. C `acp127.cpp:170–175,193–208`, `api_server.cpp:546–554`, `store.cpp:181–191`. | ACP 127(G) §§129, 202, candidate family |
| MI-03, MI-04 | Originating RI, formal FM and the DTG serialize into the heading. C `acp127.cpp:189–208,225–244`. | ACP 127(G) §§113, 129, 202, candidate family |
| MI-05, MI-06 | Date checks do not enforce month-specific day counts. The conventional filing-time parser checks shape, while the Julian form also checks ranges. Engineering observations. C `acp127.cpp:88–105,225–233,384–403`, `acp126.cpp:69–77`. | No validated normative algorithm |
| PQ-01, PQ-02, PQ-03 | Due rows sort by precedence, creation time and row ID. Link eligibility can bypass a row, and the selected priority is placed on the frame. C `store.cpp:276–298`, `core.cpp:851–877,900–906`. | ACP 127(G) §§151–152 |
| PQ-04 | Core defers dispatch while busy or on air. Active interruption remains an applicability and downstream evidence question. C `core.cpp:823–849`. | ACP 127(G) §§151–152, candidate family |
| RC-01, RC-02, RC-03, RC-04, RC-05 | Receipt matches, association, repeat detection, resend stop and separate frame state confirmed for inspected send and receive paths. C `core.cpp:1662–1672,1711–1714,2129–2208,2226`, `store.cpp:521–545`, `test_receipt_back.cpp:166–168,216–238`. | ACP 121(I) ch. 3 §VI, ACP 127(G) §206, ACP 126(C) §§319–320, candidate family |
| RC-06 | Verified engineering defect. BBS queueing is presented as delivery, and the delivery filter can hide the incoming item at this stage. C `bbs.cpp:1150–1158`, `api_inbox.cpp:396–406,829–835`. U `screens/msg/Inbox.tsx:30,129`, `screens/msg/rows.ts:107–115`. | Same receipt and custody candidate family |
| RC-07 | Verified engineering defect. The matched next-hop QSL drives a final-delivery assertion without evidence of onward receipt. Same-hop retry suppression is evidenced independently. C `core.cpp:1889–1897,2149–2208`, `bbs.cpp:1416–1430`. U `screens/msg/rows.ts:158–165`. | Same receipt and custody candidate family |
| RC-08 | Scope corrected. Compose fans out by transport target, with a receipt slot per outbound row. BBS keeps one active forward ID and tries alternatives. There is no per-formal-addressee delivery accounting within that one forward row. C `api_server.cpp:566–618`, `store.cpp:153–158`, `bbs.cpp:248,1108–1115,1150–1155,1416–1468`. | Same receipt and custody candidate family |
| RR-01, RR-02 | Heading routing indicators and formal addressees are separate in the builder. Core re-evaluates route at dispatch. BBS may strip a configured leading-header address token during forwarding. C `acp127.cpp:180–187,235–248`, `core.cpp:878–897`, `bbs.cpp:175–205,1108–1115`. | ACP 127(G) §§152, 204, 206, candidate family |
| CC-01, CC-02, CC-04 | Local cancellation persists cancel state for allowed statuses, rejects active on-air cancellation and generates no notice. U offers the same unsent prompt for several states, including already sent. C `core.cpp:1772–1791`, `api_server.cpp:3396–3404`. U `core/outbox-states.ts:7`, `screens/msg/acts.ts:170–181`. | ACP 127(G) §211, ACP 126(C) §§312–317, ACP 121(I) ch. 3 §VI, candidate family |
| CC-03 | Format line 15 can carry a correction. The received parser recognizes it. The inbox edit and retransmission tools operate on stored copies. C `acp127.cpp:292–298`, `received.cpp:429–444`, `api_inbox.cpp:1127–1138,1202–1218`. | Same correction and cancellation candidate family |

## Additional engineering observation

**MI-E01 · Framed duplicates omitted from the Activity counter.** The core detects repeat IDs for addressed, non-broadcast frames, but emits a log string outside the Activity counter’s SQL pattern. The UI displays that API value under the general “duplicates” label. This is a presentation and accounting gap. Collection of duplicate events across all paths and applicable publication requirements remain open. C `core.cpp:1674–1688,2300–2313`, `api_inbox.cpp:1471–1484,1495–1506,1912`, `test_inbox.cpp:365–371,395–400`. U `screens/msg/Activity.tsx:60,112`.

**RC-E01 · Receipt association across repeated outbound copies.** Plain retransmit can preserve the message text while creating a new outbound ID. Receipt candidate lookup considers outbound rows for the destination in reverse insertion order, without filtering for a completed send. When multiple rows have the same receipt identity, the matcher chooses the newest unreceipted match. A receipt for an earlier send can therefore appear on a newer queued copy. This is a source-level ambiguity in copy association. Its procedural significance remains open. C `api_inbox.cpp:1127–1138,1164–1175`, `core.cpp:209–220,2149–2186,2203–2208`, `store.cpp:510–525`. The cited second-receipt test at C `test_receipt_back.cpp:237–238` exercises one previously associated copy.

## Evidence blockers

| Blocker | Evidence needed and effect |
|---|---|
| B-01 · Message procedure editions | Authorized ACP 121(I), October 2010, ACP 126(C), May 1989, and ACP 127(G), November 1988, are now present locally by filename. Handling authorization for this environment and exact edition verification are pending. All six message-procedure areas lack validated applicability and paragraphs. No adjacent edition was used. |
| B-02 · Operating procedures | ACP 124(D), ACP 125(G) and ACP 131(F) are also present locally by filename, pending handling authorization and edition verification. Any requirement arising from MARS-local filing, identity, repetition, verification or operating procedure is SOURCE NEEDED: MARS manual. Such manuals remain excluded by the audit instructions. The roadmap's ACP 127 US supplement, ACP 201 and ACP 117 references have no authorized edition in the register and were excluded. |
| B-03 · Link interfaces and physical layer | The STANAG 5066 register entry identifies v1.0.2 with a filename that carries a different version label. A file with the registered name is now present. Exact edition, applicability and handling are unverified. MIL-STD-188-110A, MIL-STD-188-110D Appendix A, STANAG 4415, FED-STD-1045A and the JITC 141B stage 4 material were absent. SIS and controller states reported here are code semantics. Physical completion, ARQ and conformance remain unverified. |
| B-04 · Organizational applicability | JANAP 128, DoDI 4650.02 and AR 25-6 were identified in the register without locally supplied authorized editions. No applicability finding was made from them. |
| B-05 · Downstream and operational evidence | No station or radio-controller implementation review beyond the core boundary, no protocol performance testing and no real transmission verification. Appendix A calling and channel evaluation, Appendix C protocol completeness, scheduler interruption downstream, recipient-level custody over several hops, and live receipt timing remain unverified. |
