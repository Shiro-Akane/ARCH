# Physics model notes

Use this directory to find the sources of the physical models and data tables used by ARCH. The [Reference](../Reference.md) lists model settings, and the [validation guide](../../validation/README.md) gives measured errors for the published test cases.

## Model provenance

- [Timmes networks](TimmesNetworks.md)
  ([Chinese](TimmesNetworks.zh-CN.md)): built-in network origins and adaptation.
  The root [third-party notices](../../THIRD_PARTY_NOTICES.md) retain attribution
  and the author-contact record.
- [EOS tables](../../src/physics/eos/TabularEOS.md) and
  [physical constants](../../src/physics/constant/README.md) are maintained beside
  their implementations; this index links those contracts rather than copying them.

## Accuracy and implementation

- [AMR and geometry validation](../../validation/README.md#adaptive-mesh-refinement) explains
  conservative transfers, coordinate measures and refinement checks.
- [Diffusion validation](../../validation/README.md#diffusion) describes transport
  reference problems, convergence and measured errors.
- [Gravity validation](../../validation/README.md#gravity) covers external sources
  and the supported self-gravity boundaries, coupling and device checks.

See the [implementation ownership map](../development/ImplementationOwnership.md)
when extending a model or its numerical implementation.
