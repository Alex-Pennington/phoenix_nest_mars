# Pre-Stage-8 audit plan reconciliation

The December 10 audit plan assigns explicit claim IDs for 88 of the 89 claims in the evaluation list at greybeard-ale `2a1ea777e1e75a9089295ae645ae6c9e33af3244`. Closed ranges in the plan count toward coverage.

| Claim | Plan reconciliation |
| --- | --- |
| 5.14 | Group E contradiction 19 addresses the briefing and proofs, but the plan omits the claim ID. Assign a RECORD review comparing the dated briefing and proofs snapshots with the roadmap in effect for each. Record the source versions, stages shown, and any corrected publication. |
| 1.13 | The plan lists LQA polling as not built. The inspected core at `a5011b912009762b6a065060db8d148402cb6995` implements its API request and confirmation paths in `src/appliance-core/src/api_ale.cpp:166–217,257`. Verify controller and channel selection behavior before issuing a final verdict. |
| 1.8 | Group A requires an enforced 2048-byte limit. The inspected Core negotiates the MTU and defaults to 2048. Decide the required behavior before treating either a fixed cap or successful negotiation as a pass. Public issue #74 tracks this discrepancy. |
| 1.14 | Public issue #75 tracks group-address rejection on the inspected Core send path. The Group A behavior check remains pending. |
| 3.10 | Public issue #76 tracks the missing GUIDE question-and-answer path and refers to feature issue #57. Record whether the feature is gated or deferred before Stage 8. |

Public issues #74, #75 and #76 were all open when checked. Group B still needs a matching step and both source tips in the station run record. A planning assignment or an open issue supplies no PASS result. The audit plan also needs an explicit gate disposition for claims resolved by a record or classified as not built.
