# Spatial burn pulse

[BurnGradient.cpp](BurnGradient.cpp) registers `BurnGradient`. It initializes a
temperature pulse on a one-dimensional Cartesian domain with a selected network
composition. Setup requires burning to be enabled.

The canonical [burn-AMR input](../../validation/amr/inputs/burn_enuc_amr.par)
uses this problem to exercise burn-energy refinement indicators. The
[AMR](../../validation/README.md#adaptive-mesh-refinement) and
[restart](../../validation/README.md#io-and-restart) summaries describe migration,
native burn-state restore and sustained continuation checks.

This initializer contains no distinct AMR or ODE implementations. Those specific operations consistently remain securely embedded in the common driver and their respective numerical modules.
