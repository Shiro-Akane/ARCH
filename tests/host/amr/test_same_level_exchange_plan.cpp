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

LogicalBlockKey key(int dimension, std::uint32_t x, std::uint32_t y = 0)
{
    return {dimension, 0, x, y, 0};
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
    const auto corners=amr::make_same_level_halo_completion_plan(faces,2);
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

/** Independently prescribe correct active and face values on a periodic
 * 2x2x2 mesh. Fresh faces represent completed coarse-fine transfers; edges
 * and corners start poisoned. Check each codimension, all fields/species,
 * pitched padding, and untouched regions without using plan boxes as oracle.
 */
void test_3d_mixed_halo_completion()
{
    constexpr int extent=4,ghost=2,total_axis=extent+2*ghost;
    std::vector<SameLevelTopologyEntry> topology;
    for(unsigned z=0;z<2;++z)for(unsigned y=0;y<2;++y)for(unsigned x=0;x<2;++x)
        topology.push_back(entry({3,0,x,y,z},101+topology.size(),19));
    for(unsigned n=0;n<8;++n)for(unsigned axis=0;axis<3;++axis)
        for(unsigned side=0;side<2;++side)
            topology[n].neighbors[2*axis+side]=topology[n^(1u<<axis)].logical;
    const auto faces=amr::make_same_level_exchange_plan(
        topology,3,{extent,extent,extent},ghost,TopologyEpoch{19});
    std::array<OwnedHostBlock,8> blocks;
    const auto value=[](const OwnedHostBlock& b,int x,int y,int z,int field) {
        const int gx=(extent*int(b.logical.logical_x1)+x+2*extent)%(2*extent);
        const int gy=(extent*int(b.logical.logical_x2)+y+2*extent)%(2*extent);
        const int gz=(extent*int(b.logical.logical_x3)+z+2*extent)%(2*extent);
        const auto label=std::uint64_t(1+gx+16*gy+256*gz+4096*field);
        if(field==5)return std::bit_cast<double>(UINT64_C(0x7ff8000000000000)|label);
        if(field==3 && label%7==0)return -0.;
        return double(label);
    };
    for(unsigned n=0;n<blocks.size();++n) {
        auto& b=blocks[n];b.logical=topology[n].logical;b.handle=topology[n].handle;
        const int pitch=total_axis+1+int(n),plane=pitch*(total_axis+1),size=plane*(total_axis+1);
        b.layout={3,{ghost,ghost,ghost},{total_axis,total_axis,total_axis},{1,pitch,plane},size};
        b.species_count=2;
        for(auto& f:b.conserved)f.assign(size,-777.-n);
        b.species.assign(2*size,-888.-n);
        for(int z=-ghost;z<extent+ghost;++z)for(int y=-ghost;y<extent+ghost;++y)
            for(int x=-ghost;x<extent+ghost;++x) {
                const int codimension=int(x<0||x>=extent)+int(y<0||y>=extent)+int(z<0||z>=extent);
                if(codimension>1)continue;
                const int cell=x+ghost+(y+ghost)*pitch+(z+ghost)*plane;
                for(int f=0;f<6;++f)b.conserved[f][cell]=value(b,x,y,z,f);
                for(int sp=0;sp<2;++sp)b.species[sp*size+cell]=value(b,x,y,z,6+sp);
            }
    }
    std::array<amr::HostExchangeBlockView,8> views;
    for(unsigned n=0;n<blocks.size();++n)views[n]=blocks[n].view();
    for(int codimension=2;codimension<=3;++codimension) {
        const auto before=blocks;
        auto expected=before;
        for(auto& b:expected)for(int z=-ghost;z<extent+ghost;++z)
            for(int y=-ghost;y<extent+ghost;++y)for(int x=-ghost;x<extent+ghost;++x) {
                const int count=int(x<0||x>=extent)+int(y<0||y>=extent)+int(z<0||z>=extent);
                if(count!=codimension)continue;
                const auto cell=x+ghost+(y+ghost)*b.layout.stride[1]+(z+ghost)*b.layout.stride[2];
                for(int f=0;f<6;++f)b.conserved[f][cell]=value(b,x,y,z,f);
                for(int sp=0;sp<2;++sp)b.species[sp*b.layout.total_size+cell]=value(b,x,y,z,6+sp);
            }
        const auto plan=amr::make_same_level_halo_completion_plan(faces,codimension);
        require(plan.fingerprint==amr::compute_same_level_exchange_fingerprint(plan),
            "3-D completion fingerprint drifted");
        amr::execute_host_exchange_plan(amr::compile_host_exchange_plan(plan,views),views);
        std::size_t changed=0;
        for(unsigned n=0;n<blocks.size();++n) {
            const auto& b=blocks[n];const auto& want=expected[n];const auto& old=before[n];
            for(int f=0;f<6;++f)for(std::size_t cell=0;cell<b.conserved[f].size();++cell) {
                require(bits(b.conserved[f][cell])==bits(want.conserved[f][cell]),
                    "3-D halo copy missed analytic value or overwrote another region/padding");
                changed+=bits(b.conserved[f][cell])!=bits(old.conserved[f][cell]);
            }
            for(std::size_t cell=0;cell<b.species.size();++cell)
                require(bits(b.species[cell])==bits(want.species[cell]),"3-D halo species/padding mismatch");
        }
        require(changed>0,"3-D poisoned-halo negative control was ineffective");
    }
    for(int invalid:{0,1,4}) {
        bool rejected=false;
        try {(void)amr::make_same_level_halo_completion_plan(faces,invalid);}
        catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"invalid halo codimension accepted");
    }
    auto stale=faces;stale.fingerprint^=1;
    bool rejected=false;
    try {(void)amr::make_same_level_halo_completion_plan(stale,2);}
    catch(const std::invalid_argument&){rejected=true;}
    require(rejected,"stale face plan accepted for halo completion");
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
        test_3d_mixed_halo_completion();
        std::cout << "same-level exchange plan contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
