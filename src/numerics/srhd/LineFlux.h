/** Single-valued leaf interfaces. The symmetric fan is required only for
 * the four thermal modes. A periodic seam is evaluated by face zero.
 */
#pragma once

#include "numerics/srhd/Line.h"

namespace arch::srhd {

ARCH_INLINE const Fractions& face_composition(const Line& line, int f, bool right)
{
    using enum dispatch::BoundaryFeature;
    const int n=line.count;
    if (f==n && line.options.right==Periodic) f=0;
    if (right) return f<n ? line.mix.lower[f+1] : line.mix.upper[n];
    if (f>0) return line.mix.upper[f];
    return line.options.left==Periodic ? line.mix.upper[n] : line.mix.lower[1];
}

ARCH_INLINE Hlle thermal_face(const Line& line, int f, const FaceState& a, const FaceState& b)
{
    using enum dispatch::BoundaryFeature;
    const auto& h=line.heat;
    const auto& l=h.cells[f>0 ? f : line.count];
    const auto& r=h.cells[f<line.count ? f+1 : line.count];
    const bool edge=f==0 && line.options.left!=Periodic;
    const double ql=edge ? (line.options.left==Reflecting ? -r.lower : r.lower) : l.upper;
    const double qr=f<line.count ? r.lower : line.options.right==Reflecting ? -l.upper : l.upper;
    // Reflection reverses the two signals and preserves their maximum modulus.
    if (h.mass) h.mass[f]={0.5*a.u.D*a.v.vx,0.5*b.u.D*b.v.vx};
    return h.faces[f].solve(a,b,ql,qr,edge ? r.left : l.right,
                            f<line.count ? r.left : l.right,line.faces[f]);
}

ARCH_INLINE int interface_count(const Line& line)
{
    return line.count + (line.options.right==dispatch::BoundaryFeature::Periodic ? 0 : 1);
}

// Valid f is in [0,interface_count). Emit the signed cQ term alone for
// diagnostics. Both cells at a coarse/fine join see the identical flux.
ARCH_INLINE double solve_face(const Line& line, int f)
{
    using enum dispatch::BoundaryFeature;
    const int n=line.count;
    const auto& edge=line.edges;
    const auto a=f>0 ? edge[f].upper : line.options.left==Periodic ? edge[n].upper
        : line.options.left==Reflecting ? reflect(edge[1].lower) : edge[1].lower;
    const auto b=f<n ? edge[f+1].lower : line.options.right==Reflecting
        ? reflect(edge[n].upper) : edge[n].upper;
    const auto fan=line.heat.cells ? thermal_face(line,f,a,b) : bounds(waves(a.v),waves(b.v));
    if (!line.heat.cells)
        line.faces[f]=fan.solve(a.u,b.u,flux(a.u,a.v),flux(b.u,b.v));
    if (line.mix.cells)
        line.mix.flux[f]=partial_flux(a,b,face_composition(line,f,false),
                                     face_composition(line,f,true),fan,line.faces[f].D);
    if (f==0 && line.options.right==Periodic) {
        line.faces[n]=line.faces[0];
        if (line.mix.cells) line.mix.flux[n]=line.mix.flux[0];
        if (line.heat.cells) line.heat.faces[n]=line.heat.faces[0];
        if (line.heat.mass) line.heat.mass[n]=line.heat.mass[0];
    }
    return line.heat.cells ? c*line.heat.faces[f].average.Q : 0;
}

} // namespace arch::srhd
