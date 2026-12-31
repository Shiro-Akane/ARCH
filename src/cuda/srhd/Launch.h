/** Device launch boundary. All pointers are borrowed for one stream.
 * No AMR tree or host block may cross this interface.
 */
#pragma once

#include <cuda_runtime_api.h>

#include "driver/srhd/Statistics.h"
#include "numerics/srhd/Line.h"
#include "numerics/srhd/Parameters.h"
#include "numerics/srhd/ReactionData.h"

#include "physics/eos/eos.h"

namespace arch::srhd::device {

struct Input { Read fluid; const double* heat; };
struct Output { Write fluid; double* heat; };

enum class Fault : int {
    None, Recovery, Burn, Release, Composition, Thermal, TimeStep, Indicator, Transfer, Input
};

struct Feedback {
    Statistics stats{};
    double fastest{}, dt{std::numeric_limits<double>::infinity()};
    int fault{}, index{}, attempts{};
    Failure reason{Failure::none};
    BurnOdeStatus reaction{};
    double residual{};
};

struct Context {
    Line line;
    Parameters parameters;
    const HelmEosView* table;
    Feedback* feedback;
    const double* widths;
    int block_size;
};

struct Refinement {
    const amr::indicator::Selection* fields;
    int size, min_level, max_level;
    double refine, derefine;
};

enum class Transfer { Copy, Prolong, Restrict };
struct Source {
    int first;          // 1-based source cell on the old, physically sorted mesh
    Transfer action;
};

struct KernelInfo {
    int registers, local_bytes, active_warps, max_warps;
};

using Stream=cudaStream_t;
// The return value counts kernels enqueued on the supplied stream.
int gather(Context, Input, bool ghosts, Stream);
int courant(Context, double cfl, Stream);
int stage(Context, Input start, Output dest, double dt, double weight, Stream);
int tag(Context, Refinement, const int* levels, int* flags, Stream);
int migrate(Context, const Source*, int blocks, Output, Stream);
int burn(Context, Input, Output, BurnConfigView, bool rollback, double dt, bool first,
         BurnWorkspace*, int workers, Stream);
KernelInfo stage_info();
KernelInfo burn_info();

} // namespace arch::srhd::device
