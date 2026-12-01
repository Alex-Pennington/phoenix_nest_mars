# MARSCOMAP engineering remediation plan

**Status: ready for independent review and owner decisions.** This is a planning deliverable. The completed static audit at `a52c733da4831b345c7a979df29d1d151397e9fb` remains the evidence baseline. The core source pin is `59c492b3a11c817ce618983a51aa092d5f6146c0`. The authoritative ROADMAP v2.20 and gale-web source were read at greybeard-ale main `c4bc2e87f0706c31cf3f149152b37e1fde573176`.

## Review priorities

1. **Correct false delivery evidence.** Fix the queue/delivery projection and distinguish receiving-hop QSL from final addressee evidence. Harden correlation before any stronger receipt claims.
2. **Resolve the Stage 4 SIS decision.** The ROADMAP deliberately gives a standardized confirmation primitive a local keyed meaning in the transitional non-ARQ path. The owner must authorize any change to this contract. Preserve a single authoritative station controller, the lean SIS data path and physical-layer safeguards.
3. **Repair scoped procedural and display gaps.** Implement dual precedence only for the evidenced formats and conditions. Standardize the ALE quality display without claiming measurement conformance. Count duplicate receive events without changing deduplication.
4. **Keep applicability and verification explicit.** The plan accounts for unresolved operating profiles, national supplements, authority and later conformance evidence. Logged observations, static unit assertions and simulator outputs each prove different things.

The core remains the message center. Gale-web presents core-owned evidence and actions. The station controller owns all radio selection and control. Message precedence, service arbitration and link priority remain separate. Use data-defined service boundaries and preserve established single-precedence behavior.

## Review documents

- [Work packages](WORK_PACKAGES.md) covers current source, required changes, decisions, compatibility, acceptance, risks and rollback per package.
- [Architectural decisions](ARCHITECTURAL_DECISIONS.md) records the owner rulings required before dependent implementation.
- [Requirements traceability](REQUIREMENTS_TRACEABILITY.md) maps confirmed deficiencies, clauses and open evidence.
- [Verification plan](VERIFICATION_PLAN.md) specifies future test cases and proof limits.
- [Implementation sequence](IMPLEMENTATION_SEQUENCE.md) defines handoffs and integration gates.
- [Risk register](RISK_REGISTER.md) records failure modes and safeguards.
- [Roadmap change proposals](ROADMAP_CHANGE_PROPOSALS.md) gives stage placement for owner review.

No implementation, test execution or station work formed part of this planning pass. Controller code outside gale-web remained outside the source inspection scope. Controller-side symbols and actual deployment behavior require targeted verification in a later authorized phase. Unregistered or restricted publications were excluded. Push approval for the earlier audit checkpoint does not cover this plan.
