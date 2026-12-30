/**
 * @file ArchPortability.h
 * @brief Annotation-only portability surface shared by ordinary C++ and CUDA.
 */
#pragma once

#if defined(__CUDACC__)
#define ARCH_HOST __host__
#define ARCH_DEVICE __device__
#define ARCH_HOST_DEVICE __host__ __device__
#define ARCH_FORCE_INLINE __forceinline__
#define ARCH_INLINE __host__ __device__ __forceinline__
// Heavy shared leaves retain one numerical body but must not be force-expanded
// into every device policy combination. Host C++ keeps ordinary inline/ODR.
#define ARCH_HEAVY_INLINE __host__ __device__ __noinline__ inline
#else
#define ARCH_HOST
#define ARCH_DEVICE
#define ARCH_HOST_DEVICE
#if defined(__GNUC__) || defined(__clang__)
#define ARCH_FORCE_INLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define ARCH_FORCE_INLINE __forceinline
#else
#define ARCH_FORCE_INLINE inline
#endif
#define ARCH_INLINE inline
#define ARCH_HEAVY_INLINE inline
#endif

// MSVC ignores the standard empty-member attribute while NVCC's device pass
// applies it. Cross-address-space values must retain the same member layout.
#if defined(_WIN32) && (defined(_MSC_VER) || defined(__CUDACC__))
#define ARCH_NO_UNIQUE_ADDRESS
#else
#define ARCH_NO_UNIQUE_ADDRESS [[no_unique_address]]
#endif

// Host OpenMP requires both the configured build feature and compiler support.
// Reject silent multithreading when CMake disabled OpenMP but external flags
// still defined _OPENMP.
#if defined(ARCH_OPENMP_ENABLED) && !ARCH_OPENMP_ENABLED && defined(_OPENMP)
#error "ARCH_ENABLE_OPENMP=OFF conflicts with active compiler OpenMP (_OPENMP)"
#endif
#if defined(ARCH_OPENMP_ENABLED) && ARCH_OPENMP_ENABLED && defined(_OPENMP)
#define ARCH_USE_OPENMP 1
#else
#define ARCH_USE_OPENMP 0
#endif
