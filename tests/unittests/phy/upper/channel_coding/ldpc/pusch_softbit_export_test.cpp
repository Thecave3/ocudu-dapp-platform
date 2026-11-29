// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Device conversion of the resident PUSCH soft bits for the HARQ export.
///
/// Every fp16 bit pattern goes through the device kernel and must give the soft bit of the host conversion across
/// host LLR scales; a multi-codeblock export must read each codeblock at its stride and offset.

#include "pusch_softbit_export.h"
#include <cuda_runtime.h>
#include <gtest/gtest.h>
#include <numeric>
#include <random>
#include <vector>

using namespace ocudu;

namespace {

class PuschSoftbitExportTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    int nof_devices = 0;
    if ((cudaGetDeviceCount(&nof_devices) != cudaSuccess) || (nof_devices == 0)) {
      GTEST_SKIP() << "No CUDA device";
    }
    ASSERT_EQ(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), cudaSuccess);
  }

  void TearDown() override
  {
    cudaFree(d_in);
    cudaFree(d_out);
    if (stream != nullptr) {
      cudaStreamDestroy(stream);
    }
  }

  /// Runs the kernel on the host input and returns the soft bits.
  std::vector<int8_t>
  run(const std::vector<uint16_t>& in, unsigned nof_cbs, unsigned stride, unsigned offset, unsigned count, float scale)
  {
    EXPECT_EQ(cudaMalloc(&d_in, in.size() * sizeof(uint16_t)), cudaSuccess);
    EXPECT_EQ(cudaMalloc(&d_out, static_cast<size_t>(nof_cbs) * count), cudaSuccess);
    // On the kernel's stream: a pageable cudaMemcpy may return before its copy lands, and the kernel's stream does
    // not wait for it.
    EXPECT_EQ(cudaMemcpyAsync(d_in, in.data(), in.size() * sizeof(uint16_t), cudaMemcpyHostToDevice, stream),
              cudaSuccess);
    EXPECT_EQ(pusch_softbit_export(d_in, nof_cbs, stride, offset, count, scale, d_out, stream), cudaSuccess);
    std::vector<int8_t> out(static_cast<size_t>(nof_cbs) * count);
    EXPECT_EQ(cudaMemcpyAsync(out.data(), d_out, out.size(), cudaMemcpyDeviceToHost, stream), cudaSuccess);
    EXPECT_EQ(cudaStreamSynchronize(stream), cudaSuccess);
    cudaFree(d_in);
    cudaFree(d_out);
    d_in  = nullptr;
    d_out = nullptr;
    return out;
  }

  cudaStream_t stream = nullptr;
  uint16_t*    d_in   = nullptr;
  int8_t*      d_out  = nullptr;
};

TEST_F(PuschSoftbitExportTest, EveryFp16PatternGivesTheHostSoftBit)
{
  std::vector<uint16_t> patterns(1U << 16);
  std::iota(patterns.begin(), patterns.end(), 0);

  for (float scale : {4.0f, 5.0f, 6.0f, 8.0f}) {
    SCOPED_TRACE("scale=" + std::to_string(scale));
    std::vector<int8_t> device         = run(patterns, 1, patterns.size(), 0, patterns.size(), scale);
    unsigned            nof_mismatches = 0;
    for (unsigned bits = 0; bits != patterns.size(); ++bits) {
      const int8_t host = pusch_softbit_from_fp16(static_cast<uint16_t>(bits), scale);
      if (device[bits] != host) {
        if (nof_mismatches < 8) {
          ADD_FAILURE() << "fp16 0x" << std::hex << bits << std::dec << ": device " << int{device[bits]} << ", host "
                        << int{host};
        }
        ++nof_mismatches;
      }
    }
    EXPECT_EQ(nof_mismatches, 0U);
  }
}

TEST_F(PuschSoftbitExportTest, EachCodeblockIsReadAtItsStrideAndOffset)
{
  constexpr unsigned nof_cbs = 5;
  constexpr unsigned offset  = 2 * 384;
  constexpr unsigned stride  = 66 * 384;
  constexpr unsigned count   = stride - offset;
  constexpr float    scale   = 4.0f;

  std::mt19937                            rng(0x50f7);
  std::uniform_int_distribution<uint16_t> pattern(0, 0xffff);
  std::vector<uint16_t>                   in(nof_cbs * stride);
  std::generate(in.begin(), in.end(), [&]() { return pattern(rng); });

  std::vector<int8_t> device = run(in, nof_cbs, stride, offset, count, scale);
  for (unsigned cb = 0; cb != nof_cbs; ++cb) {
    for (unsigned i = 0; i != count; ++i) {
      ASSERT_EQ(device[cb * count + i], pusch_softbit_from_fp16(in[cb * stride + offset + i], scale))
          << "cb=" << cb << " i=" << i;
    }
  }
}

} // namespace
