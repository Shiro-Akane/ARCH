// Real backend namespaces must already be visible when classification is read.
#include "cuda/common/DeviceAllocation.h"
#include "fixtures/core/ArrayFillCases.h"
#include "math/ClassificationCases.h"
#include <cuda_runtime.h>
#include <bit>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
void checked(cudaError_t error)
{
    if (error != cudaSuccess) throw std::runtime_error(cudaGetErrorString(error));
}
template<class T> __global__ void classify_values(const T* input, unsigned* result)
{
    const int i = threadIdx.x;
    if (i < 16) result[i] = arch::test::classify(input[i]);
}
template<class T> bool check_classification()
{
    std::array<T, 16> input{};
    const auto& bits = arch::test::ClassificationCases<T>::bits;
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = std::bit_cast<T>(bits[i]);
    arch::cuda::DeviceAllocation<T> device_input;
    arch::cuda::DeviceAllocation<unsigned> device_result;
    device_input.allocate(input.size());
    device_result.allocate(input.size());
    checked(cudaMemcpy(device_input.get(), input.data(), sizeof(input), cudaMemcpyHostToDevice));
    classify_values<<<1, 32>>>(device_input.get(), device_result.get());
    checked(cudaGetLastError());
    checked(cudaDeviceSynchronize());
    std::array<unsigned, 16> actual{};
    checked(cudaMemcpy(actual.data(), device_result.get(), sizeof(actual), cudaMemcpyDeviceToHost));
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto expected = arch::test::classification_expected[i];
        if (actual[i] != expected || arch::test::classify(input[i]) != expected) {
            std::cerr << "device classification mismatch size=" << sizeof(T)
                      << " case=" << i << " expected=" << expected
                      << " actual=" << actual[i] << '\n';
            return false;
        }
    }
    return true;
}
template<class T>
__global__ void fill_values(const arch::test::FillBits<T>* bits, unsigned* result)
{
    const unsigned index = threadIdx.x;
    if (index < 16) result[index] = arch::test::fill_pattern<T>(bits[index]);
    if (index == 16) result[index] = arch::test::fill_aliased_value();
}

template<class T> bool check_fill()
{
    const auto& bits = arch::test::ClassificationCases<T>::bits;
    arch::cuda::DeviceAllocation<arch::test::FillBits<T>> device_bits;
    arch::cuda::DeviceAllocation<unsigned> device_result;
    device_bits.allocate(bits.size());
    device_result.allocate(17);
    checked(cudaMemcpy(device_bits.get(), bits.data(), sizeof(bits), cudaMemcpyHostToDevice));
    checked(cudaMemset(device_result.get(), 0, 17 * sizeof(unsigned)));
    fill_values<T><<<1, 32>>>(device_bits.get(), device_result.get());
    checked(cudaGetLastError());
    checked(cudaDeviceSynchronize());
    std::array<unsigned, 17> result{};
    checked(cudaMemcpy(result.data(), device_result.get(), sizeof(result), cudaMemcpyDeviceToHost));
    for (std::size_t index = 0; index < result.size(); ++index) {
        if (result[index] != 1) {
            std::cerr << "device array fill mismatch size=" << sizeof(T)
                      << " pattern=" << index << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (mode != "classification" && mode != "fill") {
        std::cerr << "Expected classification or fill\n";
        return 2;
    }
    int count = 0;
    const auto probe = cudaGetDeviceCount(&count);
    if (probe == cudaErrorNoDevice || probe == cudaErrorInsufficientDriver
        || (probe == cudaSuccess && count == 0)) return 77;
    try {
        checked(probe);
        if (mode == "classification") {
            if (!check_classification<float>() || !check_classification<double>()) return 1;
            std::cout << "CUDA_MATH_CLASSIFICATION_PASS float=16 double=16 host-and-device\n";
        } else {
            if (!check_fill<float>() || !check_fill<double>()) return 1;
            std::cout << "CUDA_FIXED_ARRAY_FILL_PASS float=16 double=16 elements=448 alias=2\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
