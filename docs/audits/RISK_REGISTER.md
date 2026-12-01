# Remediation risks

| ID | Package, severity and owner | Failure mode | Mitigation and rollback trigger |
|---|---|---|---|
| RK-01 | WP-01, high, Core/Kiosk | Stale clients filter out forwarded traffic or reinterpret local status as delivery. | Conservative legacy projection, stale-client regressions and saved preference review. Hold rollout if queue-to-delivery false positives persist. |
| RK-02 | WP-02, high, Core | Wrong copy receives QSL, justified retry is lost, or migration erases history. | Service-scoped keys, explicit ambiguous state, idempotent attempts and restart tests. Stop rollout on unsafe association or lost retry eligibility. Preserve additive data when rolling back. |
| RK-03 | WP-03, critical, Core/Radio | Mixed contract restarts ack clocks incorrectly or causes repeated transmission after unknown completion. | Paired compatibility matrix, per-attempt proof where supported, explicit unknown, no automatic retransmit from uncertainty. Halt on mode mismatch and reconcile before rollback. |
| RK-04 | WP-04, high, Core/Kiosk | Invalid split, duplicate common-hop dispatch, downgraded legacy handling or cross-service forwarding. | Validated roles, transactional/idempotent batch, store effective precedence, old/new fixtures. Hold queued dual work before rollback. |
| RK-05 | WP-05, medium, Core/Kiosk | Unknown shown as valid zero, or historical/engineering metric presented as current channel quality. | Explicit validity, unit and scope. Test sources and fallbacks. Reject rollout with false valid values. |
| RK-06 | WP-06, medium, Core/Kiosk | Decode and interpreted message counted twice or historical data misrepresented. | Typed category/cutover proof, retrospective coverage label, session tests and keep legacy event text. |
| RK-07 | WP-07, high, Owner/Core/Radio | Unverified profile or procedure produces a false compliance claim or a change to cancellation authority. | Require clause applicability and owner authorization per item. Withdraw unsupported behavior proposals and retain the evidence trail. |
| RK-08 | WP-08, high, verification owners | Static/fake results treated as conformance or test authorization widened. | Label proof tier, exact edition and fixture in every result. Invalidate mis-scoped evidence. Physical work remains separately authorized. |
