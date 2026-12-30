/**
 * @file CompositeMultigrid.cpp
 * @brief Build and solve the shared composite-AMR Poisson hierarchy.
 *
 * Workflow:
 * 1. Construct the finest operator from active leaves and native geometry.
 * 2. Remove one refinement level at a time, then selectively coarsen root
 *    axes while retaining enough nodes for quadratic interface stencils.
 * 3. Restrict by physical cell volume, assemble each actual coarse operator,
 *    and factor a bounded final matrix with the shared DenseLU implementation.
 * 4. Run the common V-cycle/FGMRES tasks and accept only a checked residual.
 */

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include "numerics/multigrid/CompositeMultigrid.h"

#include "numerics/linalg/DenseWrap.h"

namespace arch::multigrid {
using elliptic::CompositeCell;
using elliptic::CompositeCellHash;
using elliptic::CompositePoisson;
namespace {
/** Factor the actual bounded composite coarse operator once and invert its columns. */
template<int N>
std::vector<std::vector<double>> composite_coarse_inverse(const CompositePoisson& op) {
    DenseMatrixData<64> matrix;
    const int n=op.size();
    if(n!=N)throw std::logic_error("Invalid composite coarse extent");
    std::vector<double> basis(n),applied(n);
    for(int col=0;col<n;++col) {
        basis[col]=1.;op.apply(basis,applied);basis[col]=0.;
        for(int row=0;row<n;++row)matrix.data[row][col]=applied[row];
    }
    std::vector<double> weights(n);
    if(op.has_constant_nullspace()) {
        double total=0.;
        for(double volume:op.volumes())total+=volume;
        for(int i=0;i<n;++i) {
            weights[i]=op.volumes()[i]/total;
            matrix.data[0][i]=weights[i]; // Weighted zero-mean gauge.
        }
    }
    int pivots[64]{};
    if(!DenseLUSolver::factorize<N,64>(matrix,pivots))
        throw std::runtime_error("Composite coarse factorization failed");
    std::vector<std::vector<double>> inverse(n,std::vector<double>(n));
    for(int col=0;col<n;++col) {
        double rhs[64]{};rhs[col]=1.;
        if(op.has_constant_nullspace()) {
            for(int row=0;row<n;++row)rhs[row]-=weights[col];
            rhs[0]=0.; // Gauge row replaces one redundant equation.
        }
        DenseLUSolver::solve_with_factors<N,64>(matrix,pivots,rhs);
        for(int row=0;row<n;++row)inverse[row][col]=rhs[row];
    }
    return inverse;
}
/** Dispatch the shared fixed-capacity DenseLU at the actual coarse size. */
std::vector<std::vector<double>> composite_coarse_inverse(const CompositePoisson& op) {
    switch(op.size()) {
    case 1:return composite_coarse_inverse<1>(op);
    case 2:return composite_coarse_inverse<2>(op);
    case 4:return composite_coarse_inverse<4>(op);
    case 8:return composite_coarse_inverse<8>(op);
    case 16:return composite_coarse_inverse<16>(op);
    case 32:return composite_coarse_inverse<32>(op);
    case 64:return composite_coarse_inverse<64>(op);
    default:throw std::invalid_argument("Composite coarse operator exceeds bounded DenseLU");
    }
}
}
/** Coarsen the active leaf hierarchy while preserving the sum of child volumes. */
CompositeMultigrid::CompositeMultigrid(elliptic::CartesianMesh base,std::vector<CompositeCell> cells,
    elliptic::BoundaryKind kind,std::shared_ptr<CompositeExecution> execution)
    :execution_(execution?std::move(execution):make_host_composite_execution()) {
    build_levels(base,std::move(cells),nullptr,kind);
    setup();
}
/** Build the hierarchy from an explicit per-side Dirichlet/Neumann/Robin policy.
 *  Coarse levels keep the same side conditions and the correct nullspace. */
CompositeMultigrid::CompositeMultigrid(elliptic::CartesianMesh base,std::vector<CompositeCell> cells,
    elliptic::CompositeBoundary boundary,std::shared_ptr<CompositeExecution> execution)
    :execution_(execution?std::move(execution):make_host_composite_execution()) {
    build_levels(base,std::move(cells),&boundary,elliptic::BoundaryKind::User);
    setup();
}
/** Coarsen the active leaf hierarchy while preserving the sum of child volumes. */
void CompositeMultigrid::build_levels(elliptic::CartesianMesh base,std::vector<CompositeCell> cells,
    const elliptic::CompositeBoundary* boundary,elliptic::BoundaryKind kind) {
    const auto make_level=[&](const elliptic::CartesianMesh& mesh,std::vector<CompositeCell> leaves) {
        return boundary ? CompositePoisson(mesh,std::move(leaves),*boundary)
                        : CompositePoisson(mesh,std::move(leaves),kind);
    };
    levels_.emplace_back(make_level(base,std::move(cells)));
    for (;;) {
        const auto& fine=levels_.back().op;
        const int maximum=fine.max_level();
        // Copy the actual native domain authority unchanged. Root axes may be
        // coarsened independently below; shared global face denominators use
        // each level's actual cells, while physical root endpoints stay exact.
        auto coarse_base=fine.base();
        std::array<bool,3> coarsen_axis{};
        if (!maximum) {
            // Keep at least four nodes on every active axis so the shared
            // quadratic face stencil stays full rank. Coarsen only axes that
            // still exceed four; the resulting actual coarse matrix fits LU.
            if (coarse_base.size()<=64) break;
            for (int a=0;a<base.dimension;++a) if(coarse_base.cells[a]>4) {
                coarsen_axis[a]=true;
                coarse_base.cells[a]/=2;coarse_base.spacing[a]*=2.;
            }
            if(coarse_base.size()==fine.base().size())
                throw std::invalid_argument("Composite root exceeds bounded coarse solve");
        }
        std::unordered_map<CompositeCell,int,CompositeCellHash> lookup;
        std::vector<CompositeCell> coarse;
        std::vector<int> parents;
        for (auto cell:fine.cells()) {
            if (cell.level==maximum) {
                if (maximum) --cell.level;
                for (int a=0;a<base.dimension;++a)
                    if(maximum || coarsen_axis[a])cell.index[a]/=2;
            }
            auto [entry,added]=lookup.emplace(cell,static_cast<int>(coarse.size()));
            if (added) coarse.push_back(cell);
            parents.push_back(entry->second);
        }
        levels_.back().parent=std::move(parents);
        try {
            levels_.emplace_back(boundary
                ? CompositePoisson(coarse_base,std::move(coarse),*boundary,&fine)
                : CompositePoisson(coarse_base,std::move(coarse),kind,&fine));
        } catch (const std::invalid_argument& error) {
            throw std::invalid_argument("Composite coarse mesh cells=(" +
                std::to_string(coarse_base.cells[0]) + "," +
                std::to_string(coarse_base.cells[1]) + "," +
                std::to_string(coarse_base.cells[2]) + "), spacing=(" +
                std::to_string(coarse_base.spacing[0]) + "," +
                std::to_string(coarse_base.spacing[1]) + "," +
                std::to_string(coarse_base.spacing[2]) + "): " + error.what());
        }
        const auto& child=levels_[levels_.size()-2]; const auto& parent=levels_.back();
        std::vector<double> volume(parent.op.size());
        for(int cell=0;cell<child.op.size();++cell) volume[child.parent[cell]]+=child.op.volumes()[cell];
        for(int cell=0;cell<parent.op.size();++cell)
            if (std::abs(volume[cell]-parent.op.volumes()[cell])>32.*std::numeric_limits<double>::epsilon()*parent.op.volumes()[cell])
                throw std::logic_error("Composite restriction does not preserve cell volume");
    }
}
/** Allocate resident level arrays and upload one shared face/row/transfer algebra. */
void CompositeMultigrid::setup() {
    auto& e=*execution_;
    for(auto& l:levels_) {
        const auto& a=l.op;const int n=a.size();
        l.u=e.array<double>(n);l.rhs=e.array<double>(n);l.residual=e.array<double>(n);l.scratch=e.array<double>(n);
        l.face_values=e.array<double>(a.faces().size());l.diagonal=e.upload(a.diagonal());
        auto weights=a.volumes(); math::CompensatedSum volume;for(double v:weights)volume.add(v);
        for(double& v:weights)v/=volume.value();l.weights=e.upload(weights);
        SparseStorage faces,rows;std::vector<int> anchors;
        std::vector<double> boundary,anchor_weights;
        std::vector<unsigned char> flux_boundaries;
        bool has_flux_boundary=false;
        std::vector<std::vector<int>> adjacency(n);std::vector<std::vector<double>> signs(n);
        for(int f=0;f<static_cast<int>(a.faces().size());++f) {
            const auto& face=a.faces()[f];faces.row(face.samples,face.coefficients);
            anchors.push_back(face.left>=0?face.left:face.right);boundary.push_back(face.boundary_coefficient);
            anchor_weights.push_back(face.anchor_coefficient);
            const bool flux_boundary=a.has_flux_boundary(face);
            flux_boundaries.push_back(flux_boundary);
            has_flux_boundary|=flux_boundary;
            if(face.left>=0){adjacency[face.left].push_back(f);signs[face.left].push_back(-face.area/a.volumes()[face.left]);}
            if(face.right>=0){adjacency[face.right].push_back(f);signs[face.right].push_back(face.area/a.volumes()[face.right]);}
        }
        for(int c=0;c<n;++c)rows.row(adjacency[c],signs[c]);
        l.faces=SparseArray(e,faces);l.rows=SparseArray(e,rows);l.anchors=e.upload(anchors);l.boundary=e.upload(boundary);
        // Dirichlet/periodic-only hierarchies need no additional metadata.
        // A hierarchy with flux sides uploads one anchor weight and one byte
        // per face per topology; without a flux policy every anchor
        // coefficient is zero by construction, so the legacy specialization
        // and the null pointer agree.
        if(has_flux_boundary) {
            l.anchor_weights=e.upload(anchor_weights);
            l.flux_boundaries=e.upload(flux_boundaries);
        }
    }
    for(std::size_t level=0;level+1<levels_.size();++level) {
        auto& f=levels_[level];const auto& c=levels_[level+1];
        SparseStorage restrict,prolong;std::vector<std::vector<int>> children(c.op.size());
        std::vector<std::vector<double>> weights(c.op.size());
        for(int i=0;i<f.op.size();++i){const int p=f.parent[i];children[p].push_back(i);
            // R(r)_p = sum_{i in child(p)} (V_i/V_p) r_i.
            weights[p].push_back(f.op.volumes()[i]/c.op.volumes()[p]);
            const double one=1.;prolong.row({&p,1},{&one,1});}
        for(int i=0;i<c.op.size();++i)restrict.row(children[i],weights[i]);
        f.restriction=SparseArray(e,restrict);f.prolongation=SparseArray(e,prolong);
    }
    // Factor the actual coarse composite operator ONCE per topology. Upload
    // its bounded inverse for the same Host/CUDA V-cycle; no solve-time host
    // transfer or whole-domain vendor sparse factorization is required.
    const auto& a=levels_.back().op;const int n=a.size();
    const auto inverse=composite_coarse_inverse(a);
    SparseStorage matrix;std::vector<int> indices(n);for(int i=0;i<n;++i)indices[i]=i;
    for(const auto& row:inverse)matrix.row(indices,row);bottom_=SparseArray(e,matrix);
    const int size=op().size();source_=e.array<double>(size);x_=e.array<double>(size);
    residual_=e.array<double>(size);work_=e.array<double>(size);
    for(int i=0;i<21;++i)basis_.push_back(e.array<double>(size));
    for(int i=0;i<20;++i)correction_.push_back(e.array<double>(size));
    e.fence();
}
/** Compute a scale-safe volume-weighted mean. */
double CompositeMultigrid::mean(const Vector& x,int level) {
    auto& e=*execution_;const double scale=e.maximum(x);if(scale==0.)return 0.;
    return scale*e.reduce({x.data,nullptr,levels_[level].weights.data,x.size,ReductionKind::Product,scale});
}
/** Compute the volume-weighted inner product for Krylov orthogonalization. */
double CompositeMultigrid::dot(const Vector& x,const Vector& y,int level) {
    return execution_->reduce({x.data,y.data,levels_[level].weights.data,x.size,ReductionKind::Product});
}
/** Compute the scale-safe volume-weighted RMS residual. */
double CompositeMultigrid::norm(const Vector& x,int level) {
    auto& e=*execution_;const double scale=e.maximum(x);if(scale==0.)return 0.;
    return scale*std::sqrt(e.reduce({x.data,x.data,levels_[level].weights.data,x.size,ReductionKind::Product,scale,scale}));
}
/** Remove the periodic nullspace on the selected composite level. */
void CompositeMultigrid::project(Vector& x,int level) {
    if(levels_[level].op.has_constant_nullspace())
        execution_->project(x,levels_[level].weights);
}
/** Apply the same face derivative coefficients on host or device. */
void CompositeMultigrid::gradient(const Vector& x,Vector& out,const Vector& boundary) {
    const auto& l=levels_.front();
    const FaceView faces{l.faces.view(),l.anchors.data,l.boundary.data,l.anchor_weights.data,l.flux_boundaries.data};
    // Select the face work ONCE per level, outside the face loop: a level with
    // no flux-boundary datum takes the branch-free legacy specialization.
    if(l.flux_boundaries.data)
        execution_->run(GradientWork{out.size,faces,x.data,boundary.data,out.data});
    else
        execution_->run(LegacyGradientWork{out.size,faces,x.data,boundary.data,out.data});
}
/** Subtract the inhomogeneous face contribution from the source. */
void CompositeMultigrid::boundary_rhs(Vector& rhs,const Vector& values) {
    auto& l=levels_.front();execution_->fill(l.scratch);
    gradient(l.scratch,l.face_values,values);
    execution_->run(RowsWork{rhs.size,l.rows.view(),l.face_values.data,rhs.data,-1.,1.});
}
/** Apply the conservative face divergence operator on a resident vector. */
void CompositeMultigrid::apply(int level,const Vector& x,Vector& out) {
    auto& l=levels_[level];auto& e=*execution_;
    const FaceView faces{l.faces.view(),l.anchors.data,l.boundary.data,l.anchor_weights.data,l.flux_boundaries.data};
    // Same once-per-level selection as the public gradient path.
    if(l.flux_boundaries.data)
        e.run(GradientWork{l.face_values.size,faces,x.data,nullptr,l.face_values.data});
    else
        e.run(LegacyGradientWork{l.face_values.size,faces,x.data,nullptr,l.face_values.data});
    e.run(RowsWork{out.size,l.rows.view(),l.face_values.data,out.data});
}
/** Run three damped Jacobi sweeps on one hierarchy level. */
void CompositeMultigrid::smooth(int level) {
    auto& l=levels_[level];
    for(int s=0;s<3;++s){apply(level,l.u,l.scratch);
        execution_->run(JacobiWork{l.u.size,l.u.data,l.rhs.data,l.scratch.data,l.diagonal.data});project(l.u,level);}
}
/** Apply one multigrid V-cycle, including signed residual transfer. */
void CompositeMultigrid::cycle(int level) {
    auto& f=levels_[level];auto& e=*execution_;
    if(level+1==static_cast<int>(levels_.size())) {
        e.run(RowsWork{f.u.size,bottom_.view(),f.rhs.data,f.u.data});project(f.u,level);return;
    }
    smooth(level);apply(level,f.u,f.residual);e.linear(f.residual,1.,f.rhs,-1.,f.residual);project(f.residual,level);
    auto& c=levels_[level+1];
    e.run(RowsWork{c.rhs.size,f.restriction.view(),f.residual.data,c.rhs.data});project(c.rhs,level+1);
    e.fill(c.u);cycle(level+1);
    e.run(RowsWork{f.u.size,f.prolongation.view(),c.u.data,f.u.data,1.,1.});project(f.u,level);smooth(level);
}
/** Use a zero-start V-cycle as an FGMRES preconditioner. */
void CompositeMultigrid::precondition(const Vector& rhs,Vector& out) {
    auto& f=levels_.front();auto& e=*execution_;
    e.linear(f.rhs,1.,rhs);project(f.rhs);e.fill(f.u);cycle(0);e.linear(out,1.,f.u);
}
/** Upload a host source and download the accepted potential. */
SolveResult CompositeMultigrid::solve(std::span<const double> rhs,SolveControl control) {
    elliptic::validate_values(rhs,op().size());auto input=execution_->upload(rhs);
    SolveResult result;result.report=solve(input,control);
    if(result.report.status==SolveStatus::Converged)result.potential=execution_->download(x_);
    return result;
}
/** Solve the resident Poisson system with restarted flexible GMRES and verify the original residual. */
SolveReport CompositeMultigrid::solve(const Vector& rhs,SolveControl control) {
    if(rhs.size!=op().size())throw std::invalid_argument("Composite source extent mismatch");
    if(!std::isfinite(control.relative_tolerance)||control.relative_tolerance<0.||control.relative_tolerance>=1.||
       !std::isfinite(control.absolute_tolerance)||control.absolute_tolerance<0.||control.max_cycles<1||
       (control.relative_tolerance==0.&&control.absolute_tolerance==0.))throw std::invalid_argument("Invalid composite convergence controls");
    auto& e=*execution_;SolveReport report;
    report.rhs_rms=norm(rhs);report.removed_rhs_mean=op().has_constant_nullspace()?mean(rhs):0.;
    if(!std::isfinite(report.rhs_rms))return report;
    // Same documented FP64 roundoff bound as CompositePoisson::validate_compatibility:
    // a genuine volume-weighted mass imbalance (for example nonzero mass with
    // homogeneous Neumann data) is rejected before any projection.
    if(report.rhs_rms!=0.&&std::abs(report.removed_rhs_mean/report.rhs_rms)>
        CompositePoisson::compatibility_roundoff)
        throw std::invalid_argument("Incompatible composite RHS for a constant-nullspace boundary");
    e.linear(source_,1.,rhs);project(source_);const double scale=norm(source_);
    report.rhs_rms=scale;report.target=std::max(control.absolute_tolerance,control.relative_tolerance*scale);
    const bool use_initial = has_accepted_potential_;
    has_accepted_potential_ = false;
    report.initial_residual=report.residual=scale;
    if(scale<=report.target){
        e.fill(x_);
        report.status=SolveStatus::Converged;
        has_accepted_potential_ = true;
        return report;
    }
    // Normalize b by ||b||_V; FGMRES solves A*(phi/||b||_V)=b/||b||_V.
    // The previous accepted potential is an initial guess, never a substitute
    // for the new source or for the independently checked physical residual.
    e.linear(source_,1./scale,source_);
    if(use_initial) e.linear(x_,1./scale,x_);
    else e.fill(x_);
    project(x_);
    const double target=report.target/scale;
    bool first_residual = true;
    constexpr int restart=20;
    bool refine_physical_residual=false;
    for(;;) {
        if(refine_physical_residual) {
            // The normalized Krylov residual can be below target while
            // rescaling and evaluating A*x in physical units loses digits.
            // Refine from the independently checked physical residual,
            // rather than publishing an iterate that misses its contract.
            e.linear(residual_,1./scale,work_);
            e.linear(x_,1./scale,x_);
            refine_physical_residual=false;
        } else {
            apply(0,x_,work_);e.linear(residual_,1.,source_,-1.,work_);
        }
        const double residual_norm=norm(residual_);report.residual=residual_norm*scale;
        if(first_residual) {
            report.initial_residual=report.residual;
            first_residual=false;
        }
        if(!std::isfinite(residual_norm))return report;
        if(residual_norm<=target) {
            e.linear(x_,scale,x_);project(x_);apply(0,x_,work_);
            e.linear(work_,1.,rhs,-1.,work_,-report.removed_rhs_mean);report.residual=norm(work_);
            if(std::isfinite(report.residual)&&report.residual<=report.target) {
                report.status=SolveStatus::Converged;
                has_accepted_potential_ = true;
                return report;
            }
            if(!std::isfinite(report.residual)||report.cycles>=control.max_cycles)
                return report;
            refine_physical_residual=true;
            continue;
        }
        if(report.cycles>=control.max_cycles){report.status=SolveStatus::MaxCycles;return report;}
        project(residual_);const double beta=norm(residual_);
        if(!std::isfinite(beta)||beta==0.)return report;
        e.linear(basis_[0],1./beta,residual_);
        double h[restart+1][restart]{},cosine[restart]{},sine[restart]{},g[restart+1]{};g[0]=beta;int count=0;
        for(int j=0;j<restart&&report.cycles<control.max_cycles;++j) {
            ++report.cycles;precondition(basis_[j],correction_[j]);apply(0,correction_[j],work_);project(work_);
            // Twice-iterated modified Gram-Schmidt: w <- w - sum_i h_ij*v_i.
            for(int pass=0;pass<2;++pass)for(int i=0;i<=j;++i){const double value=dot(work_,basis_[i]);h[i][j]+=value;e.linear(work_,1.,work_,-value,basis_[i]);}
            h[j+1][j]=norm(work_);const double next=h[j+1][j];if(!std::isfinite(next))return report;
            for(int i=0;i<j;++i){const double first=cosine[i]*h[i][j]+sine[i]*h[i+1][j];
                h[i+1][j]=-sine[i]*h[i][j]+cosine[i]*h[i+1][j];h[i][j]=first;}
            const double length=std::hypot(h[j][j],h[j+1][j]);if(!std::isfinite(length)||length==0.)return report;
            cosine[j]=h[j][j]/length;sine[j]=h[j+1][j]/length;h[j][j]=length;h[j+1][j]=0.;
            g[j+1]=-sine[j]*g[j];g[j]*=cosine[j];count=j+1;
            if(std::abs(g[j+1])<=0.5*target||next==0.)break;
            e.linear(basis_[j+1],1./next,work_);
        }
        double y[restart]{};
        // Solve upper-triangular H*y=g; phi <- phi + sum_j y_j*M_j^-1*v_j.
        for(int i=count-1;i>=0;--i){y[i]=g[i];for(int j=i+1;j<count;++j)y[i]-=h[i][j]*y[j];
            y[i]/=h[i][i];e.linear(x_,1.,x_,y[i],correction_[i]);}
        project(x_);
    }
}

void CompositeMultigrid::save_macro_step_initial_guess() {
    auto& e = *execution_;
    if (has_accepted_potential_) {
        if (macro_saved_x_.size != x_.size) {
            macro_saved_x_ = e.array<double>(x_.size);
        }
        e.linear(macro_saved_x_, 1.0, x_);
        e.fence();
    }
    macro_saved_has_accepted_potential_ = has_accepted_potential_;
    macro_savepoint_valid_ = true;
}

void CompositeMultigrid::restore_macro_step_initial_guess() {
    if (!macro_savepoint_valid_)
        throw std::logic_error("CompositeMultigrid has no saved macro-step initial guess");
    auto& e = *execution_;
    if (macro_saved_has_accepted_potential_) {
        if (macro_saved_x_.size != x_.size)
            throw std::logic_error("CompositeMultigrid saved initial guess extent drifted");
        e.linear(x_, 1.0, macro_saved_x_);
        e.fence();
    }
    has_accepted_potential_ = macro_saved_has_accepted_potential_;
}
}
