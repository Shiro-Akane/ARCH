# Burn input sets

[be_nr_reference.par](be_nr_reference.par), [bd.par](bd.par) and
[ros4.par](ros4.par) initialize the same uniform aprox13/Helmholtz burn problem
with the respective ODE method. They use the production
[BurnOneZone](../../../simulation/BurnOneZone/README.md) initializer and driver.

[Burn validation](../../README.md#burning-and-networks) owns the thermal reference, comparison intervals
and acceptance budgets; [time_reference.py](../time_reference.py) provides the
independent time-integration checks. The BE_NR reference is an internally converged trajectory; the Python checks
provide the independent time-integration reference.

All three current inputs explicitly declare the numerical energy bound, HLL
wave-speed policy and Coulomb multiplier. The shared controller/inspection
fixture reads the same [bd.par](bd.par).

Preserve the input identity with each result. Run-specific overrides belong
in the recorded execution recipe rather than unrecorded edits to these files.
