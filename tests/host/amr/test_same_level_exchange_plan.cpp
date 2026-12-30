/**
 * @file test_same_level_exchange_plan.cpp
 * @brief Check same-level ghost exchange plans and host data movement.
 *
 * Periodic wrapping, corner ordering and pitched storage are exercised along
 * with rejection of invalid neighbor topology.
 */
#include "amr/exchange/ExchangePlan.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {

using amr::BlockHandle;
using amr::BlockUid;
using amr::ExchangeFace;
using amr::ExchangePhaseId;
using amr::LogicalBlockKey;
using amr::SameLevelTopologyEntry;
using amr::TopologyEpoch;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

LogicalBlockKey key(int dimension, std::uint32_t x, std::uint32_t y = 0, std::uint32_t z = 0)
{
    return {dimension, 0, x, y, z};
}

SameLevelTopologyEntry entry(
    LogicalBlockKey logical, std::uint64_t uid, std::uint64_t epoch)
{
    SameLevelTopologyEntry result{};
    result.logical = logical;
    result.handle = BlockHandle{BlockUid{uid}, TopologyEpoch{epoch}};
    return result;
}

void connect(
    SameLevelTopologyEntry& left, ExchangeFace left_face,
    SameLevelTopologyEntry& right, ExchangeFace right_face)
{
    left.neighbors[static_cast<std::size_t>(left_face)] = right.logical;
    right.neighbors[static_cast<std::size_t>(right_face)] = left.logical;
}

void test_two_block_1d()
{
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(1, 0), 11, 7), entry(key(1, 1), 12, 7)};
    connect(topology[0], ExchangeFace::X1Upper,
            topology[1], ExchangeFace::X1Lower);

    const auto plan = amr::make_same_level_exchange_plan(
        topology, 1, {8, 1, 1}, 2, TopologyEpoch{7});
    require(amr::compute_same_level_exchange_fingerprint(plan)
                == plan.fingerprint,
            "1D plan fingerprint cannot be independently revalidated");
    require(plan.dimension == 1, "1D plan dimension drifted");
    require(plan.ghost_depth == 2, "1D ghost depth drifted");
    require(plan.operations.size() == 2,
            "two-block interface must be directed both ways");
    require(plan.phases[0].id == ExchangePhaseId::X
                && plan.phases[0].first == 0
                && plan.phases[0].count == 2,
            "1D X phase metadata drifted");
    require(plan.phases[1].count == 0 && plan.phases[2].count == 0,
            "inactive phases must be empty");

    const auto& left_upper = plan.operations[0];
    const auto& right_lower = plan.operations[1];
    require(left_upper.destination.logical == key(1, 0)
                && left_upper.source.logical == key(1, 1),
            "left upper logical endpoint mapping drifted");
    require(left_upper.destination_box.first == std::array<std::int32_t, 3>{8, 0, 0}
                && left_upper.destination_box.extent == std::array<std::uint32_t, 3>{2, 1, 1}
                && left_upper.source_box.first == std::array<std::int32_t, 3>{0, 0, 0},
            "left upper ghost/source boxes drifted");
    require(right_lower.destination.logical == key(1, 1)
                && right_lower.source.logical == key(1, 0),
            "right lower logical endpoint mapping drifted");
    require(right_lower.destination_box.first == std::array<std::int32_t, 3>{-2, 0, 0}
                && right_lower.source_box.first == std::array<std::int32_t, 3>{6, 0, 0},
            "right lower ghost/source boxes drifted");
    require(plan.fingerprint == UINT64_C(0xf8086a26b2a9896e),
            "1D plan fingerprint drifted from the independent FNV oracle");

    auto stale = plan;
    stale.operations[0].source_box.first[0] += 1;
    require(amr::compute_same_level_exchange_fingerprint(stale)
                != stale.fingerprint,
            "mutated logical plan retained a valid fingerprint");
}

void test_single_block_periodic_wrap()
{
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(1, 0), 13, 8)};
    topology[0].neighbors[static_cast<std::size_t>(
        ExchangeFace::X1Lower)] = topology[0].logical;
    topology[0].neighbors[static_cast<std::size_t>(
        ExchangeFace::X1Upper)] = topology[0].logical;

    const auto plan = amr::make_same_level_exchange_plan(
        topology, 1, {8, 1, 1}, 2, TopologyEpoch{8});
    require(plan.operations.size() == 2,
            "single-block periodic wrap must emit both directed faces");
    require(plan.phases[0].first == 0 && plan.phases[0].count == 2
                && plan.phases[1].count == 0
                && plan.phases[2].count == 0,
            "single-block periodic phase metadata drifted");

    const auto& lower = plan.operations[0];
    const auto& upper = plan.operations[1];
    require(lower.source.logical == topology[0].logical
                && lower.destination.logical == topology[0].logical
                && lower.source.handle == topology[0].handle
                && lower.destination.handle == topology[0].handle,
            "periodic lower self-wrap endpoints drifted");
    require(lower.destination_box.first
                    == std::array<std::int32_t, 3>{-2, 0, 0}
                && lower.source_box.first
                    == std::array<std::int32_t, 3>{6, 0, 0},
            "periodic lower self-wrap boxes drifted");
    require(upper.source.logical == topology[0].logical
                && upper.destination.logical == topology[0].logical
                && upper.source.handle == topology[0].handle
                && upper.destination.handle == topology[0].handle,
            "periodic upper self-wrap endpoints drifted");
    require(upper.destination_box.first
                    == std::array<std::int32_t, 3>{8, 0, 0}
                && upper.source_box.first
                    == std::array<std::int32_t, 3>{0, 0, 0},
            "periodic upper self-wrap boxes drifted");
    require(amr::compute_same_level_exchange_fingerprint(plan)
                == plan.fingerprint,
            "single-block periodic fingerprint cannot be revalidated");
}

std::vector<SameLevelTopologyEntry> make_2x2()
{
    std::vector<SameLevelTopologyEntry> result{
        entry(key(2, 0, 0), 21, 9), entry(key(2, 1, 0), 22, 9),
        entry(key(2, 0, 1), 23, 9), entry(key(2, 1, 1), 24, 9)};
    connect(result[0], ExchangeFace::X1Upper,
            result[1], ExchangeFace::X1Lower);
    connect(result[2], ExchangeFace::X1Upper,
            result[3], ExchangeFace::X1Lower);
    connect(result[0], ExchangeFace::X2Upper,
            result[2], ExchangeFace::X2Lower);
    connect(result[1], ExchangeFace::X2Upper,
            result[3], ExchangeFace::X2Lower);
    return result;
}

void test_2x2_phase_and_permutation()
{
    auto topology = make_2x2();
    const auto authority = amr::make_same_level_exchange_plan(
        topology, 2, {8, 6, 1}, 2, TopologyEpoch{9});
    require(authority.operations.size() == 8,
            "2x2 plan directed operation count drifted");
    require(authority.phases[0].count == 4
                && authority.phases[1].first == 4
                && authority.phases[1].count == 4
                && authority.phases[2].first == 8
                && authority.phases[2].count == 0,
            "2x2 phase ranges drifted");

    const auto y_operation = std::find_if(
        authority.operations.begin(), authority.operations.end(),
        [](const auto& operation) {
            return operation.phase == ExchangePhaseId::Y;
        });
    require(y_operation != authority.operations.end(),
            "2x2 plan omitted Y exchange");
    require(y_operation->source_box.first[0] == -2
                && y_operation->source_box.extent[0] == 12
                && y_operation->destination_box.first[0] == -2
                && y_operation->destination_box.extent[0] == 12,
            "Y phase must include completed X ghosts for corners");

    std::reverse(topology.begin(), topology.end());
    const auto permuted = amr::make_same_level_exchange_plan(
        topology, 2, {8, 6, 1}, 2, TopologyEpoch{9});
    require(permuted.fingerprint == authority.fingerprint
                && permuted.operations == authority.operations
                && permuted.phases == authority.phases,
            "plan depends on block traversal order");
}

void test_invalid_topology_rejected()
{
    auto topology = make_2x2();
    topology[3].handle.epoch = TopologyEpoch{10};
    bool stale_rejected = false;
    try {
        (void)amr::make_same_level_exchange_plan(
            topology, 2, {8, 6, 1}, 2, TopologyEpoch{9});
    } catch (const std::invalid_argument&) {
        stale_rejected = true;
    }
    require(stale_rejected, "mixed/stale topology epoch accepted");

    topology = make_2x2();
    topology[0].neighbors[static_cast<std::size_t>(
        ExchangeFace::X1Upper)] = std::nullopt;
    bool asymmetric_rejected = false;
    try {
        (void)amr::make_same_level_exchange_plan(
            topology, 2, {8, 6, 1}, 2, TopologyEpoch{9});
    } catch (const std::invalid_argument&) {
        asymmetric_rejected = true;
    }
    require(asymmetric_rejected, "nonreciprocal neighbor relation accepted");

    std::vector<SameLevelTopologyEntry> one_sided_self{
        entry(key(1, 0), 31, 11)};
    one_sided_self[0].neighbors[static_cast<std::size_t>(
        ExchangeFace::X1Lower)] = one_sided_self[0].logical;
    bool one_sided_self_rejected = false;
    try {
        (void)amr::make_same_level_exchange_plan(
            one_sided_self, 1, {8, 1, 1}, 2, TopologyEpoch{11});
    } catch (const std::invalid_argument&) {
        one_sided_self_rejected = true;
    }
    require(one_sided_self_rejected,
            "one-sided self-periodic neighbor relation accepted");
}

void test_logical_only_bootstrap_plan()
{
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(1, 0), 0, 0), entry(key(1, 1), 0, 0)};
    connect(topology[0], ExchangeFace::X1Upper,
            topology[1], ExchangeFace::X1Lower);
    const auto plan = amr::make_same_level_exchange_plan(
        topology, 1, {8, 1, 1}, 2, TopologyEpoch{});
    require(!amr::is_valid(plan.epoch) && plan.operations.size() == 2,
            "logical-only bootstrap plan drifted");
}

struct OwnedHostBlock {
    LogicalBlockKey logical{};
    BlockHandle handle{};
    amr::HostExchangeLayout layout{};
    std::array<std::vector<double>, 6> conserved;
    std::vector<double> species;
    int species_count = 0;

    amr::HostExchangeBlockView view()
    {
        amr::HostExchangeBlockView result{};
        result.logical = logical;
        result.handle = handle;
        result.layout = layout;
        for (std::size_t field = 0; field < conserved.size(); ++field)
            result.conserved[field] = conserved[field].data();
        result.species = species_count == 0 ? nullptr : species.data();
        result.species_count = species_count;
        result.species_stride = layout.total_size;
        return result;
    }
};

OwnedHostBlock make_owned_host_block(
    const SameLevelTopologyEntry& topology, int pitch, int species_count)
{
    OwnedHostBlock result{};
    result.logical = topology.logical;
    result.handle = topology.handle;
    result.layout = {
        1, {2, 0, 0}, {12, 1, 1},
        {1, pitch, pitch}, pitch};
    result.species_count = species_count;
    for (auto& field : result.conserved)
        field.assign(static_cast<std::size_t>(pitch), -777.0);
    result.species.assign(
        static_cast<std::size_t>(species_count * pitch), -888.0);
    return result;
}

std::uint64_t bits(double value)
{
    return std::bit_cast<std::uint64_t>(value);
}

void test_host_executor_bitwise_and_pitch()
{
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(1, 0), 31, 12), entry(key(1, 1), 32, 12)};
    connect(topology[0], ExchangeFace::X1Upper,
            topology[1], ExchangeFace::X1Lower);
    const auto plan = amr::make_same_level_exchange_plan(
        topology, 1, {8, 1, 1}, 2, TopologyEpoch{12});

    auto left = make_owned_host_block(topology[0], 16, 2);
    auto right = make_owned_host_block(topology[1], 20, 2);
    for (int logical_i = 0; logical_i < 8; ++logical_i) {
        const int left_index = left.layout.active_origin[0] + logical_i;
        const int right_index = right.layout.active_origin[0] + logical_i;
        for (int field = 0; field < 6; ++field) {
            left.conserved[field][left_index] =
                1000.0 + 100.0 * field + logical_i;
            right.conserved[field][right_index] =
                2000.0 + 100.0 * field + logical_i;
        }
        for (int species = 0; species < 2; ++species) {
            left.species[species * left.layout.total_size + left_index] =
                3000.0 + 100.0 * species + logical_i;
            right.species[species * right.layout.total_size + right_index] =
                4000.0 + 100.0 * species + logical_i;
        }
    }
    right.conserved[0][2] = std::bit_cast<double>(UINT64_C(0x7ff8000000000042));
    right.conserved[1][2] = std::bit_cast<double>(UINT64_C(0x8000000000000000));
    left.conserved[4][9] = std::bit_cast<double>(UINT64_C(0x7ff0000000000000));

    std::array<amr::HostExchangeBlockView, 2> views{
        left.view(), right.view()};
    const auto compiled = amr::compile_host_exchange_plan(plan, views);
    amr::execute_host_exchange_plan(compiled, views);
    amr::HostExchangeWorkspace workspace;
    amr::execute_host_exchange_plan(compiled, views, workspace);
    const auto capacity = workspace.values.capacity();
    require(capacity != 0, "reusable Host workspace was not allocated");
    amr::execute_host_exchange_plan(compiled, views, workspace);
    require(workspace.values.capacity() == capacity,
        "steady-state Host workspace did not retain capacity");

    for (int depth = 0; depth < 2; ++depth) {
        const int left_destination = 10 + depth;
        const int right_source = 2 + depth;
        const int right_destination = depth;
        const int left_source = 8 + depth;
        for (int field = 0; field < 6; ++field) {
            require(bits(left.conserved[field][left_destination])
                        == bits(right.conserved[field][right_source]),
                    "Host upper interface copy is not bitwise exact");
            require(bits(right.conserved[field][right_destination])
                        == bits(left.conserved[field][left_source]),
                    "Host lower interface copy is not bitwise exact");
        }
        for (int species = 0; species < 2; ++species) {
            require(bits(left.species[
                             species * left.layout.total_size
                             + left_destination])
                        == bits(right.species[
                             species * right.layout.total_size + right_source]),
                    "Host upper species copy is not bitwise exact");
            require(bits(right.species[
                             species * right.layout.total_size
                             + right_destination])
                        == bits(left.species[
                             species * left.layout.total_size + left_source]),
                    "Host lower species copy is not bitwise exact");
        }
    }
}

/** A coarse-fine Y fill happens after the ordinary face sweep. Its fresh edge
 * values must reach both X-neighbors' corners before a transverse face stencil
 * runs. Poisoned old corners are the negative control; active cells and face
 * interiors must remain bit-identical during this final corner-only copy.
 */
void test_mixed_face_corner_completion()
{
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(2,0,0),51,13),entry(key(2,1,0),52,13)};
    connect(topology[0],ExchangeFace::X1Upper,topology[1],ExchangeFace::X1Lower);
    const auto faces=amr::make_same_level_exchange_plan(topology,2,{4,4,1},2,TopologyEpoch{13});
    const auto corners=amr::make_same_level_corner_completion_plan(faces, {0, 0, 0});
    require(corners.fingerprint==amr::compute_same_level_exchange_fingerprint(corners),"corner fingerprint drifted");
    std::array<OwnedHostBlock,2> blocks;
    for(int n=0;n<2;++n) {
        auto& block=blocks[n];block.logical=topology[n].logical;block.handle=topology[n].handle;
        const int pitch=8+2*n,total=8*pitch;
        block.layout={2,{2,2,0},{8,8,1},{1,pitch,total},total};block.species_count=2;
        for(auto& field:block.conserved)field.assign(total,-777.-n);
        block.species.assign(2*total,-888.-n);
        // Simulate the completed coarse-fine face fill, including distinct
        // values in every field/species at the two transverse edges.
        for(int j:{-2,-1,4,5})for(int i=0;i<4;++i) {
            const int cell=(j+2)*pitch+i+2;
            for(int field=0;field<6;++field)block.conserved[field][cell]=10000.*n+1000.*field+100.*(j+2)+i;
            for(int sp=0;sp<2;++sp)block.species[sp*total+cell]=20000.*n+1000.*sp+100.*(j+2)+i;
        }
    }
    const auto before=blocks;
    std::array<amr::HostExchangeBlockView,2> views{blocks[0].view(),blocks[1].view()};
    const auto compiled=amr::compile_host_exchange_plan(corners,views);
    amr::execute_host_exchange_plan(compiled,views);
    for(int n=0;n<2;++n)for(int j=-2;j<6;++j)for(int i=-2;i<6;++i) {
        const auto& block=blocks[n];const auto& donor=before[1-n];const auto& old=before[n];
        const int cell=(j+2)*block.layout.stride[1]+i+2;
        const bool copied=(j<0||j>=4)&&(n==0?i>=4:i<0);
        const int from=(j+2)*donor.layout.stride[1]+(n==0?i-4:i+4)+2;
        for(int field=0;field<6;++field)require(bits(block.conserved[field][cell])==
            bits(copied?donor.conserved[field][from]:old.conserved[field][cell]),"corner completion changed a non-corner or missed fresh donor");
        for(int sp=0;sp<2;++sp)require(bits(block.species[sp*block.layout.total_size+cell])==
            bits(copied?donor.species[sp*donor.layout.total_size+from]:old.species[sp*old.layout.total_size+cell]),"corner species copy drifted");
    }
    require(before[0].conserved[4][6]!=blocks[0].conserved[4][6],"poisoned corner negative control was ineffective");
}

void test_3d_corner_and_isolated_diagonal_completion()
{
    // 3D L-shaped chain (0,0,0) --X-- (1,0,0) --Y-- (1,1,0) plus an isolated
    // checkerboard diagonal block (0,1,1) that shares no face with (1,0,0).
    std::vector<SameLevelTopologyEntry> topology{
        entry(key(3, 0, 0, 0), 61, 17),
        entry(key(3, 1, 0, 0), 62, 17),
        entry(key(3, 1, 1, 0), 63, 17),
        entry(key(3, 0, 1, 1), 64, 17)};
    connect(topology[0], ExchangeFace::X1Upper, topology[1], ExchangeFace::X1Lower);
    connect(topology[1], ExchangeFace::X2Upper, topology[2], ExchangeFace::X2Lower);

    const auto faces = amr::make_same_level_exchange_plan(
        topology, 3, {4, 4, 4}, 2, TopologyEpoch{17});
    const auto corners = amr::make_same_level_corner_completion_plan(faces, {0, 0, 0});
    require(corners.fingerprint == amr::compute_same_level_exchange_fingerprint(corners),
            "3D corner completion fingerprint drifted");

    std::array<OwnedHostBlock, 4> blocks;
    for (int n = 0; n < 4; ++n) {
        auto& block = blocks[n];
        block.logical = topology[n].logical;
        block.handle = topology[n].handle;
        const int pitch = 10;
        const int stride_z = 8 * pitch;
        const int total = 8 * stride_z;
        block.layout = {3, {2, 2, 2}, {8, 8, 8}, {1, pitch, stride_z}, total};
        block.species_count = 1;
        for (auto& field : block.conserved) field.assign(total, -900.0 - n);
        block.species.assign(total, -500.0 - n);

        // Populate active interiors and fresh Z-face halos (simulating coarse-fine Z fill).
        for (int k = -2; k < 6; ++k) {
            for (int j = 0; j < 4; ++j) {
                for (int i = 0; i < 4; ++i) {
                    const int cell = (k + 2) * stride_z + (j + 2) * pitch + (i + 2);
                    for (int f = 0; f < 6; ++f) {
                        block.conserved[f][cell] =
                            100000.0 * (n + 1) + 10000.0 * f + 100.0 * (k + 2) + 10.0 * j + i;
                    }
                    block.species[cell] = 0.25 * (n + 1);
                }
            }
        }
    }

    const auto before = blocks;
    std::array<amr::HostExchangeBlockView, 4> views{
        blocks[0].view(), blocks[1].view(), blocks[2].view(), blocks[3].view()};
    const auto compiled_faces = amr::compile_host_exchange_plan(faces, views);
    const auto compiled_corners = amr::compile_host_exchange_plan(corners, views);
    amr::execute_host_exchange_plan(compiled_faces, views);
    amr::execute_host_exchange_plan(compiled_corners, views);

    // 1. Verify (1,0,0) received (1,1,0)'s +Z face halo into its (+Y, +Z) edge.
    {
        const auto& dst = blocks[1];
        const auto& donor = before[2];
        for (int k : {-2, -1, 4, 5}) {
            for (int j : {4, 5}) {
                for (int i = 0; i < 4; ++i) {
                    const int dst_cell = (k + 2) * dst.layout.stride[2] + (j + 2) * dst.layout.stride[1] + (i + 2);
                    const int src_cell = (k + 2) * donor.layout.stride[2] + (j - 4 + 2) * donor.layout.stride[1] + (i + 2);
                    require(bits(dst.conserved[0][dst_cell]) == bits(donor.conserved[0][src_cell]),
                            "3D (+Y, +-Z) tangential edge ghost was not completed");
                }
            }
        }
    }

    // 2. Verify isolated diagonal (0,1,1) -> (1,0,0)'s (-X, +Y, +Z) 3D corner
    //    AND (0,0,0)'s (+Y, +Z) 3D edge!
    {
        const auto& dst_corner = blocks[1];
        const auto& dst_edge = blocks[0];
        const auto& donor = before[3];
        for (int k : {4, 5}) {
            for (int j : {4, 5}) {
                for (int i : {-2, -1}) {
                    const int dst_cell = (k + 2) * dst_corner.layout.stride[2]
                        + (j + 2) * dst_corner.layout.stride[1] + (i + 2);
                    const int src_cell = (k - 4 + 2) * donor.layout.stride[2]
                        + (j - 4 + 2) * donor.layout.stride[1] + (i + 4 + 2);
                    require(bits(dst_corner.conserved[0][dst_cell]) == bits(donor.conserved[0][src_cell]),
                            "3D isolated diagonal corner was not completed");
                }
                for (int i = 0; i < 4; ++i) {
                    const int dst_cell = (k + 2) * dst_edge.layout.stride[2]
                        + (j + 2) * dst_edge.layout.stride[1] + (i + 2);
                    const int src_cell = (k - 4 + 2) * donor.layout.stride[2]
                        + (j - 4 + 2) * donor.layout.stride[1] + (i + 2);
                    require(bits(dst_edge.conserved[0][dst_cell]) == bits(donor.conserved[0][src_cell]),
                            "3D isolated diagonal edge was not completed");
                }
            }
        }
    }

    // 3. Active interiors must remain bit-identical across all blocks.
    for (int n = 0; n < 4; ++n) {
        for (int k = 0; k < 4; ++k) {
            for (int j = 0; j < 4; ++j) {
                for (int i = 0; i < 4; ++i) {
                    const int cell = (k + 2) * blocks[n].layout.stride[2]
                        + (j + 2) * blocks[n].layout.stride[1] + (i + 2);
                    require(bits(blocks[n].conserved[0][cell]) == bits(before[n].conserved[0][cell]),
                            "3D corner completion mutated active interior cell");
                }
            }
        }
    }
}

void test_single_writer_negative_and_3d_axis_permutations()
{
    // 1. Negative controls: overlapping destination writes inside any phase must be rejected.
    {
        std::vector<SameLevelTopologyEntry> topology{
            entry(key(2, 0, 0), 71, 21), entry(key(2, 1, 0), 72, 21)};
        connect(topology[0], ExchangeFace::X1Upper, topology[1], ExchangeFace::X1Lower);
        const auto faces = amr::make_same_level_exchange_plan(
            topology, 2, {4, 4, 1}, 2, TopologyEpoch{21});
        auto corrupted = amr::make_same_level_corner_completion_plan(faces, {0, 0, 0});
        amr::validate_same_level_phase_unique_writers(faces);
        amr::validate_same_level_phase_unique_writers(corrupted);

        // Inject a duplicate operation in Phase 0 so two operations write the same ghost cells.
        require(corrupted.phases[0].count > 0, "2D corner plan Phase X unexpectedly empty");
        const auto dup_op = corrupted.operations[corrupted.phases[0].first];
        corrupted.operations.insert(
            corrupted.operations.begin() + static_cast<std::ptrdiff_t>(corrupted.phases[0].first),
            dup_op);
        corrupted.phases[0].count += 1;
        for (std::size_t p = 1; p < corrupted.phases.size(); ++p)
            if (corrupted.phases[p].count > 0) corrupted.phases[p].first += 1;

        bool rejected = false;
        try {
            amr::validate_same_level_phase_unique_writers(corrupted);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "single-writer verifier accepted duplicate phase destination");
    }

    // 2. All 6 axis permutations in 3D: O(0,0,0) --a0-- A --a1-- B plus diagonal D at +a1,+a2.
    const std::array<std::array<int, 3>, 6> perms{{
        {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}}};
    const std::array<ExchangeFace, 3> upper_face{
        ExchangeFace::X1Upper, ExchangeFace::X2Upper, ExchangeFace::X3Upper};
    const std::array<ExchangeFace, 3> lower_face{
        ExchangeFace::X1Lower, ExchangeFace::X2Lower, ExchangeFace::X3Lower};

    for (std::size_t pidx = 0; pidx < perms.size(); ++pidx) {
        const auto [a0, a1, a2] = perms[pidx];
        std::array<std::array<std::uint32_t, 3>, 4> coords{};
        coords[0] = {0, 0, 0};
        coords[1] = {0, 0, 0}; coords[1][a0] = 1;
        coords[2] = coords[1]; coords[2][a1] = 1;
        coords[3] = {0, 0, 0}; coords[3][a1] = 1; coords[3][a2] = 1;

        std::vector<SameLevelTopologyEntry> topology{
            entry(key(3, coords[0][0], coords[0][1], coords[0][2]), 80 + 4 * pidx, 23),
            entry(key(3, coords[1][0], coords[1][1], coords[1][2]), 81 + 4 * pidx, 23),
            entry(key(3, coords[2][0], coords[2][1], coords[2][2]), 82 + 4 * pidx, 23),
            entry(key(3, coords[3][0], coords[3][1], coords[3][2]), 83 + 4 * pidx, 23)};
        connect(topology[0], upper_face[a0], topology[1], lower_face[a0]);
        connect(topology[1], upper_face[a1], topology[2], lower_face[a1]);

        const auto faces = amr::make_same_level_exchange_plan(
            topology, 3, {4, 4, 4}, 2, TopologyEpoch{23});
        const auto corners = amr::make_same_level_corner_completion_plan(faces, {0, 0, 0});
        amr::validate_same_level_phase_unique_writers(faces);
        amr::validate_same_level_phase_unique_writers(corners);

        std::array<OwnedHostBlock, 4> blocks;
        for (int n = 0; n < 4; ++n) {
            auto& b = blocks[n];
            b.logical = topology[n].logical;
            b.handle = topology[n].handle;
            const int pitch = 10, stride_z = 8 * pitch, total = 8 * stride_z;
            b.layout = {3, {2, 2, 2}, {8, 8, 8}, {1, pitch, stride_z}, total};
            b.species_count = 1;
            for (auto& field : b.conserved) field.assign(total, -950.0 - n);
            b.species.assign(total, -450.0 - n);
            // Populate active interiors and fresh a2-face halos (simulating coarse-fine a2 fill).
            for (int k = (a2 == 2 ? -2 : 0); k < (a2 == 2 ? 6 : 4); ++k) {
                for (int j = (a2 == 1 ? -2 : 0); j < (a2 == 1 ? 6 : 4); ++j) {
                    for (int i = (a2 == 0 ? -2 : 0); i < (a2 == 0 ? 6 : 4); ++i) {
                        const int cell = (k + 2) * stride_z + (j + 2) * pitch + (i + 2);
                        b.conserved[0][cell] = 10000.0 * (n + 1) + 100.0 * (k + 2)
                            + 10.0 * (j + 2) + (i + 2);
                        b.species[cell] = 0.2 * (n + 1);
                    }
                }
            }
        }
        const auto before = blocks;
        std::array<amr::HostExchangeBlockView, 4> views{
            blocks[0].view(), blocks[1].view(), blocks[2].view(), blocks[3].view()};
        amr::execute_host_exchange_plan(amr::compile_host_exchange_plan(faces, views), views);
        amr::execute_host_exchange_plan(amr::compile_host_exchange_plan(corners, views), views);

        // Check A's (-a0, +a1, +a2) corner copied directly from isolated diagonal D's interior.
        std::array<int, 3> dst_c{0, 0, 0};
        dst_c[a0] = -1; dst_c[a1] = 4; dst_c[a2] = 4;
        std::array<int, 3> src_c = dst_c;
        src_c[a0] += 4; src_c[a1] -= 4; src_c[a2] -= 4;
        const int dst_idx = (dst_c[2] + 2) * blocks[1].layout.stride[2]
            + (dst_c[1] + 2) * blocks[1].layout.stride[1] + (dst_c[0] + 2);
        const int src_idx = (src_c[2] + 2) * before[3].layout.stride[2]
            + (src_c[1] + 2) * before[3].layout.stride[1] + (src_c[0] + 2);
        require(bits(blocks[1].conserved[0][dst_idx]) == bits(before[3].conserved[0][src_idx]),
                "3D axis-permutation corner was not completed from isolated diagonal octant");

        // Check A's (+a1, +a2) tangential edge copied from B's fresh +a2 halo.
        std::array<int, 3> edge_dst{1, 1, 1};
        edge_dst[a1] = 4; edge_dst[a2] = 5;
        std::array<int, 3> edge_src = edge_dst;
        edge_src[a1] -= 4;
        const int ed_idx = (edge_dst[2] + 2) * blocks[1].layout.stride[2]
            + (edge_dst[1] + 2) * blocks[1].layout.stride[1] + (edge_dst[0] + 2);
        const int es_idx = (edge_src[2] + 2) * before[2].layout.stride[2]
            + (edge_src[1] + 2) * before[2].layout.stride[1] + (edge_src[0] + 2);
        require(bits(blocks[1].conserved[0][ed_idx]) == bits(before[2].conserved[0][es_idx]),
                "3D axis-permutation tangential edge missed fresh coarse-fine face donor");
    }
}

} // namespace

int main()
{
    try {
        test_two_block_1d();
        test_single_block_periodic_wrap();
        test_2x2_phase_and_permutation();
        test_invalid_topology_rejected();
        test_logical_only_bootstrap_plan();
        test_host_executor_bitwise_and_pitch();
        test_mixed_face_corner_completion();
        test_3d_corner_and_isolated_diagonal_completion();
        test_single_writer_negative_and_3d_axis_permutations();
        std::cout << "same-level exchange plan contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
