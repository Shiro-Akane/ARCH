/** Private storage of one selected SRHD device. Reallocation is legal only
 * after completion of all borrowers on the owning stream. Active cells are
 * packed in increasing x, independently of pool IDs and Morton output order.
 */
#pragma once

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <vector>

#include "cuda/common/DeviceAllocation.h"
#include "cuda/srhd/Launch.h"

namespace arch::srhd::device {

template<class T> using Buffer=cuda::ReusableDeviceAllocation<T>;

struct Traffic {
    std::size_t upload{}, download{}, kernels{}, fences{}, allocations{}, replacements{}, bytes{}, peak{};
    std::size_t imports{}, exports{}, transfers{};

    template<class T> void reserve(Buffer<T>& b, std::size_t size)
    {
        if (size<=b.size()) return;
        const auto old=b.size();
        b.reserve(size);
        ++allocations;
        if (old) ++replacements;
        // ReusableDeviceAllocation allocates the replacement before release.
        peak=std::max(peak,bytes+size*sizeof(T));
        bytes+=(size-old)*sizeof(T);
    }
};

// Owners contain no device context in their destructors. Session outlives
// them and the enclosing executor establishes completion before release.
class Session {
    int device_;
    Stream stream_{};
public:
    Traffic traffic{};
    explicit Session(int device) : device_(device)
    {
        cuda::check_cuda(cudaSetDevice(device),"Select SRHD CUDA device");
        cuda::check_cuda(cudaStreamCreateWithFlags(&stream_,cudaStreamNonBlocking),
                         "Create SRHD stream");
    }
    Session(const Session&)=delete;
    Session& operator=(const Session&)=delete;
    ~Session() { cuda::require_cuda_success_or_terminate(cudaStreamDestroy(stream_)); }
    Stream stream() const { return stream_; }
    void drain() noexcept { cuda::set_device_and_quiesce_or_terminate(device_,stream_); }
    void complete()
    {
        cuda::check_cuda(cudaStreamSynchronize(stream_),"Complete SRHD device work");
        ++traffic.fences;
    }
    template<class T> void send(Buffer<T>& dst, const T* src, std::size_t size)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (size>dst.size() || !src || !size) throw std::logic_error("Invalid SRHD upload extent.");
        cuda::check_cuda(cudaMemcpyAsync(dst.get(),src,sizeof(T)*size,cudaMemcpyHostToDevice,stream_),
                         "Upload SRHD data");
        traffic.upload+=sizeof(T)*size;
    }
    template<class T> void receive(T* dst, const Buffer<T>& src, std::size_t size)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (size>src.size() || !dst || !size) throw std::logic_error("Invalid SRHD download extent.");
        cuda::check_cuda(cudaMemcpyAsync(dst,src.get(),sizeof(T)*size,cudaMemcpyDeviceToHost,stream_),
                         "Download SRHD data");
        traffic.download+=sizeof(T)*size;
    }
};

struct Shape {
    int cells;
    bool matter, heat;
    std::size_t fluid_size() const
    {
        const int fields=6+(matter ? Fractions::count : 0);
        if (cells<=0 || cells>std::numeric_limits<int>::max()/fields)
            throw std::length_error("SRHD field indexing exceeds the packed plane limit.");
        return std::size_t(cells)*fields;
    }
    std::size_t size() const { return fluid_size()+(heat ? std::size_t(cells) : 0); }
    Input read(SrState model, const double* p) const
    {
        return {model.packed(p,fluid_size(),cells),heat ? p+fluid_size() : nullptr};
    }
    Output write(SrState model, double* p) const
    {
        return {model.packed(p,fluid_size(),cells),heat ? p+fluid_size() : nullptr};
    }
};

struct Workspace {
    Buffer<Cell> cells;
    Buffer<Traces> traces;
    Buffer<SrConserved> flux;
    Buffer<Fractions> composition, lower, upper, partial;
    Buffer<HeatSample> thermal;
    Buffer<HeatFace> conduction;
    Buffer<PartialFace> mass;
    Buffer<BurnWorkspace> burn;

    void reserve(Shape shape, Traffic& t)
    {
        const std::size_t n=shape.cells;
        t.reserve(cells,n+2);
        t.reserve(traces,n+1);
        t.reserve(flux,n+1);
        if (shape.matter) {
            t.reserve(composition,n+2);
            t.reserve(lower,n+1);
            t.reserve(upper,n+1);
            t.reserve(partial,n+1);
            t.reserve(burn,std::min<std::size_t>(4096,n));
        }
        if (shape.heat) {
            t.reserve(thermal,n+2);
            t.reserve(conduction,n+1);
            if (shape.matter) t.reserve(mass,n+1);
        }
    }

    Line view(Shape shape, LineOptions options) const
    {
        return {options,shape.cells,cells.get(),traces.get(),flux.get(),
                {composition.get(),lower.get(),upper.get(),partial.get()},
                {thermal.get(),conduction.get(),mass.get()}};
    }
};

} // namespace arch::srhd::device
