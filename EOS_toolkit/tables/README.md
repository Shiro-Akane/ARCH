# Runtime table datasets

[helmholtz/](helmholtz/README.md) contains the maintained Helmholtz runtime table.
[baryon/](baryon/README.md) contains the unmodified EOS2/EOS4 finite-temperature
author tables, with their separate CC BY 4.0 license and explicit supported
subdomain. All three runtime tables use Git LFS. Additional datasets belong
with their own source/license record, not a new EOS-specific runtime policy.

The [EOS table guide](../README.md) owns layout, parameter-path and new-dataset
requirements. [Third-party notices](../../THIRD_PARTY_NOTICES.md) retain table
provenance, integrity requirements and redistribution information.

You should keep only canonical runtime data in this location. In contrast, table generators, exploratory conversions, and scientific comparison records belong strictly to their respective owning tools or to [EOS validation](../../validation/README.md#equation-of-state)—do not create a secondary runtime-data tree for them here.
