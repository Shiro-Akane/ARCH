# Case-facing headers

User cases include the stable public entry points (plus optional `<CaseConfiguration.h>` when declaring custom case parameters):

```cpp
#include <UserInterface.h>
#include <GlobalDefs.h>
```

Case translation units under `simulation/` compile with `include/` alone and have
no direct `src/` search root. Build cases through the ARCH project; moving a checkout requires
fresh CMake configuration, not edits to case includes. These headers forward to
the single internal owners and contain no duplicated declarations or physics.
They are not a standalone installed SDK. `<GlobalDefs.h>` also exports the
shared `arch::constants` CGS namespaces, including `math::pi` and the
gravity constant; cases never include `physics/constant/PhysicalConstants.h`.

Inputs and outputs use CGS, including IdealGas. Explicit heat capacities use
`erg/(g K)`; ARCH does not implicitly convert user values. See the
[case guide](../docs/guides/SimulationCase.md) and
[header convention](../docs/development/ImplementationOwnership.md#source-layout-and-public-case-headers).
