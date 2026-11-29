// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Block-level DFT in shared memory for sizes 2^k and 3 x 2^k.
///
/// A Stockham autosort transform: a radix-3 stage when the size has the factor, radix-16 stages (16-point DFTs in
/// registers) for large sizes or radix-4 stages for small ones, and a radix-2 stage when the size needs it. No bit
/// reversal; the input and output are in natural order. Both buffers carry one pad element per 32 so the strided
/// stores of the first stage and the strided loads of every stage fall on distinct banks. Forward transforms only.
///
/// Usage, by every thread of a block of shared_fft::geometry<N>::THREADS threads:
///   - write the input to buffer a at shared_fft::pad(n), then __syncthreads();
///   - cuFloatComplex* out = shared_fft::transform<N>(a, b, twiddle);
///   - read the output at out[shared_fft::pad(k)].
/// Each buffer holds geometry<N>::PADDED elements (shmem_bytes(N) for both); the twiddle table holds W_N^k,
/// k < N, as a shared_fft::twiddle_table provides. An inverse transform is the conjugate of the forward transform
/// of the conjugated input. The host side selects a kernel instantiation with shared_fft::dispatch_size and opts
/// it into its dynamic shared memory with shared_fft::enable_dynamic_shared_memory.

#pragma once

#include <cstdlib>
#include <cuComplex.h>
#include <cuda_runtime.h>
#include <type_traits>

namespace shared_fft {

constexpr int MIN_SIZE = 128;
constexpr int MAX_SIZE = 8192;

/// True for the sizes the transform handles: 2^k and 3 x 2^k within [MIN_SIZE, MAX_SIZE].
__host__ __device__ constexpr bool size_supported(int n)
{
  const int p2 = ((n % 3) == 0) ? n / 3 : n;
  return (n >= MIN_SIZE) && (n <= MAX_SIZE) && ((p2 & (p2 - 1)) == 0);
}

/// Dynamic shared memory of the two padded buffers of a size.
__host__ __device__ constexpr size_t shmem_bytes(int n)
{
  return 2U * static_cast<size_t>(n + n / 32) * sizeof(cuFloatComplex);
}

/// Index of element i in a padded buffer.
__device__ __forceinline__ int pad(int i)
{
  return i + (i >> 5);
}

template <int N>
struct geometry {
  static_assert(size_supported(N), "shared_fft handles DFT sizes of 2^k or 3 x 2^k");
  static constexpr bool RADIX3_HEAD = (N % 3) == 0;
  // the power-of-two part
  static constexpr int P2     = RADIX3_HEAD ? N / 3 : N;
  static constexpr int LOG2P2 = __builtin_ctz(P2);
  /// Large sizes use radix-16 stages (N/16 threads); small ones keep more threads busy with radix-4 stages.
  static constexpr int    RADIX16_STAGES = (N >= 2048) ? LOG2P2 / 4 : 0;
  static constexpr int    RADIX4_STAGES  = (LOG2P2 - 4 * RADIX16_STAGES) / 2;
  static constexpr bool   RADIX2_TAIL    = (LOG2P2 % 2) != 0;
  static constexpr int    WORK           = (RADIX16_STAGES > 0) ? N / 16 : N / 4;
  static constexpr int    THREADS        = (WORK > 1024) ? 1024 : ((WORK < 64) ? 64 : WORK);
  static constexpr int    PADDED         = N + N / 32;
  static constexpr size_t SHMEM          = shmem_bytes(N);
};

/// True when the device's per-block shared-memory limit admits the transform of a supported size.
inline bool device_supports(int n)
{
  static const size_t limit = [] {
    int device = 0;
    int bytes  = 0;
    if ((cudaGetDevice(&device) != cudaSuccess) ||
        (cudaDeviceGetAttribute(&bytes, cudaDevAttrMaxSharedMemoryPerBlockOptin, device) != cudaSuccess)) {
      (void)cudaGetLastError();
      return size_t{0};
    }
    return static_cast<size_t>(bytes);
  }();
  return size_supported(n) && (shmem_bytes(n) <= limit);
}

/// Calls f(std::integral_constant<int, N>{}) for the supported size n and returns its result; false otherwise.
template <typename F>
inline bool dispatch_size(int n, F&& f)
{
  switch (n) {
    case 128:
      return f(std::integral_constant<int, 128>{});
    case 192:
      return f(std::integral_constant<int, 192>{});
    case 256:
      return f(std::integral_constant<int, 256>{});
    case 384:
      return f(std::integral_constant<int, 384>{});
    case 512:
      return f(std::integral_constant<int, 512>{});
    case 768:
      return f(std::integral_constant<int, 768>{});
    case 1024:
      return f(std::integral_constant<int, 1024>{});
    case 1536:
      return f(std::integral_constant<int, 1536>{});
    case 2048:
      return f(std::integral_constant<int, 2048>{});
    case 3072:
      return f(std::integral_constant<int, 3072>{});
    case 4096:
      return f(std::integral_constant<int, 4096>{});
    case 6144:
      return f(std::integral_constant<int, 6144>{});
    case 8192:
      return f(std::integral_constant<int, 8192>{});
    default:
      return false;
  }
}

/// Raises the dynamic shared-memory limit of a kernel to the two buffers of size N. The largest sizes exceed the
/// default limit; call once per instantiation before its first launch.
template <int N, typename Kernel>
inline bool enable_dynamic_shared_memory(Kernel kernel)
{
  if (cudaFuncSetAttribute(kernel, cudaFuncAttributeMaxDynamicSharedMemorySize, static_cast<int>(geometry<N>::SHMEM)) !=
      cudaSuccess) {
    (void)cudaGetLastError();
    return false;
  }
  return true;
}

/// Twiddle table W_N^k = exp(-2 pi j k / N), k < N.
static __global__ void init_twiddle_kernel(cuFloatComplex* __restrict__ d_twiddle, int n)
{
  const int idx = blockIdx.x * blockDim.x + threadIdx.x;
  if (idx >= n) {
    return;
  }
  double s;
  double c;
  sincospi(-2.0 * static_cast<double>(idx) / static_cast<double>(n), &s, &c);
  d_twiddle[idx] = make_cuFloatComplex(static_cast<float>(c), static_cast<float>(s));
}

/// Device twiddle table of one DFT size, rebuilt when the size changes. Releasing frees device memory and
/// therefore synchronises the device; handles release only on destruction or reconfiguration.
class twiddle_table
{
public:
  /// Makes the table hold size n, filling it on the stream; true when ready.
  bool ensure(int n, cudaStream_t stream)
  {
    if (ready(n)) {
      return true;
    }
    release();
    if (cudaMalloc(&d_table, static_cast<size_t>(n) * sizeof(cuFloatComplex)) != cudaSuccess) {
      (void)cudaGetLastError();
      d_table = nullptr;
      return false;
    }
    constexpr int THREADS = 256;
    init_twiddle_kernel<<<(n + THREADS - 1) / THREADS, THREADS, 0, stream>>>(d_table, n);
    if (cudaGetLastError() != cudaSuccess) {
      release();
      return false;
    }
    dft_size = n;
    return true;
  }

  void release()
  {
    if (d_table != nullptr) {
      cudaFree(d_table);
      d_table = nullptr;
    }
    dft_size = 0;
  }

  bool                  ready(int n) const { return (d_table != nullptr) && (dft_size == n); }
  const cuFloatComplex* data() const { return d_table; }

private:
  cuFloatComplex* d_table  = nullptr;
  int             dft_size = 0;
};

namespace detail {

__device__ __forceinline__ cuFloatComplex cadd(cuFloatComplex a, cuFloatComplex b)
{
  return make_cuFloatComplex(a.x + b.x, a.y + b.y);
}
__device__ __forceinline__ cuFloatComplex csub(cuFloatComplex a, cuFloatComplex b)
{
  return make_cuFloatComplex(a.x - b.x, a.y - b.y);
}
__device__ __forceinline__ cuFloatComplex cmul(cuFloatComplex a, cuFloatComplex b)
{
  return make_cuFloatComplex(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}
/// Multiplies by -j.
__device__ __forceinline__ cuFloatComplex cmul_neg_j(cuFloatComplex a)
{
  return make_cuFloatComplex(a.y, -a.x);
}

/// 3-point DFT in place: X1 = a - (b + c) / 2 - j (sqrt(3) / 2) (b - c), X2 its conjugate-symmetric twin.
__device__ __forceinline__ void dft3(cuFloatComplex& a, cuFloatComplex& b, cuFloatComplex& c)
{
  constexpr float      SIN60 = 0.86602540378443865f;
  const cuFloatComplex s     = cadd(b, c);
  const cuFloatComplex d     = csub(b, c);
  const cuFloatComplex m     = make_cuFloatComplex(a.x - 0.5f * s.x, a.y - 0.5f * s.y);
  // -j sin60 (b - c)
  const cuFloatComplex r = make_cuFloatComplex(SIN60 * d.y, -SIN60 * d.x);
  a                      = cadd(a, s);
  b                      = cadd(m, r);
  c                      = csub(m, r);
}

/// 4-point DFT in place.
__device__ __forceinline__ void dft4(cuFloatComplex& a0, cuFloatComplex& a1, cuFloatComplex& a2, cuFloatComplex& a3)
{
  const cuFloatComplex s02 = cadd(a0, a2);
  const cuFloatComplex d02 = csub(a0, a2);
  const cuFloatComplex s13 = cadd(a1, a3);
  const cuFloatComplex d13 = cmul_neg_j(csub(a1, a3));
  a0                       = cadd(s02, s13);
  a1                       = cadd(d02, d13);
  a2                       = csub(s02, s13);
  a3                       = csub(d02, d13);
}

/// 16-point DFT of a[0..15] in place, output in natural order: four 4-point DFTs over a[i + 4r], the internal
/// twiddles W16^(iq), four 4-point DFTs across i, and a 4x4 transpose.
__device__ __forceinline__ void dft16(cuFloatComplex a[16])
{
  // cos(pi/8)
  constexpr float C1 = 0.92387953251128674f;
  // sin(pi/8)
  constexpr float S1 = 0.38268343236508978f;
  // cos(pi/4)
  constexpr float C2 = 0.70710678118654752f;
#pragma unroll
  for (int i = 0; i < 4; ++i) {
    dft4(a[i], a[i + 4], a[i + 8], a[i + 12]);
  }
  // W16^1
  a[1 + 4] = cmul(a[1 + 4], make_cuFloatComplex(C1, -S1));
  // W16^2
  a[1 + 8] = cmul(a[1 + 8], make_cuFloatComplex(C2, -C2));
  // W16^3
  a[1 + 12] = cmul(a[1 + 12], make_cuFloatComplex(S1, -C1));
  // W16^2
  a[2 + 4] = cmul(a[2 + 4], make_cuFloatComplex(C2, -C2));
  // W16^4
  a[2 + 8] = cmul_neg_j(a[2 + 8]);
  // W16^6
  a[2 + 12] = cmul(a[2 + 12], make_cuFloatComplex(-C2, -C2));
  // W16^3
  a[3 + 4] = cmul(a[3 + 4], make_cuFloatComplex(S1, -C1));
  // W16^6
  a[3 + 8] = cmul(a[3 + 8], make_cuFloatComplex(-C2, -C2));
  // W16^9
  a[3 + 12] = cmul(a[3 + 12], make_cuFloatComplex(-C1, S1));
#pragma unroll
  for (int q = 0; q < 4; ++q) {
    dft4(a[4 * q], a[1 + 4 * q], a[2 + 4 * q], a[3 + 4 * q]);
  }
#pragma unroll
  for (int p = 0; p < 4; ++p) {
#pragma unroll
    for (int q = p + 1; q < 4; ++q) {
      const cuFloatComplex t = a[p + 4 * q];
      a[p + 4 * q]           = a[q + 4 * p];
      a[q + 4 * p]           = t;
    }
  }
}

} // namespace detail

/// Transforms the N elements of buffer x (padded, natural order) and returns the buffer that holds the result
/// (padded, natural order); the other buffer is scratch. Called by every thread of the block, which has already
/// synchronised after writing x. Ns is the length of the sub-sequences transformed so far; the radix-3 stage comes
/// first, so every later Ns is 3 times a power of two and the sub-sequence index is a modulo.
template <int N>
__device__ __forceinline__ cuFloatComplex*
transform(cuFloatComplex* x, cuFloatComplex* y, const cuFloatComplex* __restrict__ twiddle)
{
  using G = geometry<N>;
  using namespace detail;
  int Ns = 1;
  if constexpr (G::RADIX3_HEAD) {
    for (int n = threadIdx.x; n < N / 3; n += G::THREADS) {
      cuFloatComplex a0 = x[pad(n)];
      cuFloatComplex a1 = x[pad(n + N / 3)];
      cuFloatComplex a2 = x[pad(n + 2 * N / 3)];
      dft3(a0, a1, a2);
      y[pad(3 * n)]     = a0;
      y[pad(3 * n + 1)] = a1;
      y[pad(3 * n + 2)] = a2;
    }
    __syncthreads();
    cuFloatComplex* t = x;
    x                 = y;
    y                 = t;
    Ns                = 3;
  }
#pragma unroll 1
  for (int stage = 0; stage < G::RADIX16_STAGES; ++stage) {
    for (int n = threadIdx.x; n < N / 16; n += G::THREADS) {
      const int      k = n % Ns;
      cuFloatComplex a[16];
#pragma unroll
      for (int m = 0; m < 16; ++m) {
        a[m] = x[pad(n + m * (N / 16))];
      }
      if (Ns > 1) {
        // W_(16Ns)^(k m) = W_N^(k m N / 16Ns): successive powers of W_(16Ns)^k.
        const cuFloatComplex w  = twiddle[k * (N / (16 * Ns))];
        cuFloatComplex       wm = w;
#pragma unroll
        for (int m = 1; m < 16; ++m) {
          a[m] = cmul(a[m], wm);
          wm   = cmul(wm, w);
        }
      }
      dft16(a);
      // (n / Ns) 16Ns + k
      const int out = (n - k) * 16 + k;
#pragma unroll
      for (int m = 0; m < 16; ++m) {
        y[pad(out + m * Ns)] = a[m];
      }
    }
    __syncthreads();
    cuFloatComplex* t = x;
    x                 = y;
    y                 = t;
    Ns *= 16;
  }
#pragma unroll 1
  for (int stage = 0; stage < G::RADIX4_STAGES; ++stage) {
    for (int n = threadIdx.x; n < N / 4; n += G::THREADS) {
      const int      k  = n % Ns;
      cuFloatComplex a0 = x[pad(n)];
      cuFloatComplex a1 = x[pad(n + N / 4)];
      cuFloatComplex a2 = x[pad(n + N / 2)];
      cuFloatComplex a3 = x[pad(n + 3 * N / 4)];
      if (Ns > 1) {
        const int tw = k * (N / (4 * Ns));
        a1           = cmul(a1, twiddle[tw]);
        a2           = cmul(a2, twiddle[2 * tw]);
        a3           = cmul(a3, twiddle[3 * tw]);
      }
      dft4(a0, a1, a2, a3);
      const int out        = (n - k) * 4 + k;
      y[pad(out)]          = a0;
      y[pad(out + Ns)]     = a1;
      y[pad(out + 2 * Ns)] = a2;
      y[pad(out + 3 * Ns)] = a3;
    }
    __syncthreads();
    cuFloatComplex* t = x;
    x                 = y;
    y                 = t;
    Ns *= 4;
  }
  if constexpr (G::RADIX2_TAIL) {
    for (int n = threadIdx.x; n < N / 2; n += G::THREADS) {
      const int            k   = n % Ns;
      const cuFloatComplex a0  = x[pad(n)];
      const cuFloatComplex a1  = cmul(x[pad(n + N / 2)], twiddle[k * (N / (2 * Ns))]);
      const int            out = (n - k) * 2 + k;
      y[pad(out)]              = cadd(a0, a1);
      y[pad(out + Ns)]         = csub(a0, a1);
    }
    __syncthreads();
    x = y;
  }
  return x;
}

} // namespace shared_fft
