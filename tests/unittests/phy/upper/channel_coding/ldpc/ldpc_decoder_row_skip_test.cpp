// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Row skipping of the CUDA box-plus LDPC decoders leaves the decoded bits unchanged.
///
/// An extension row of the base graph whose degree-1 parity column holds no input LLR sends exactly zero
/// check-to-variable messages towards the other columns, so the decoders skip it. Each case decodes the same input
/// twice, with every row processed and with the rows skipped, and requires the decoded words and the iteration count to
/// be identical. The one-codeblock kernel takes codeword LLRs with the parity columns past a code-rate cut erased, or
/// a scattered set of them as after HARQ combining; the BG1/Z384 direct kernel takes rate-matched LLRs.

#include "ocudu/adt/bit_buffer.h"
#include "ocudu/phy/upper/channel_coding/channel_coding_factories.h"
#include "ocudu/phy/upper/channel_coding/ldpc/ldpc_encoder.h"
#include "ocudu/phy/upper/channel_coding/ldpc/ldpc_encoder_buffer.h"
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <gtest/gtest.h>
#include <ocudu_phy_cuda.h>
#include <random>
#include <string>
#include <vector>

using namespace ocudu;
using namespace ocudu::ldpc;

namespace {

/// Words reserved per codeblock for the decoder output, more than any configuration writes.
constexpr unsigned output_words_per_cb = 512;

/// Decoded words and average iterations of one decode.
struct decode_outcome {
  std::vector<uint32_t> words;
  float                 avg_iterations = 0.0F;
};

class LdpcDecoderRowSkipTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_EQ(ocudu_phy_cuda_init(), NR_LDPC_SUCCESS);
    ASSERT_EQ(ldpc_decoder_create(&decoder), NR_LDPC_SUCCESS);
    ASSERT_EQ(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), cudaSuccess);
    encoder_factory = create_ldpc_encoder_factory_sw("generic");
    ASSERT_NE(encoder_factory, nullptr);
  }

  void TearDown() override
  {
    ASSERT_EQ(ldpc_decoder_set_row_skip(1), NR_LDPC_SUCCESS);
    for (void* ptr : device_allocations) {
      cudaFree(ptr);
    }
    if (decoder != nullptr) {
      ldpc_decoder_destroy(decoder);
    }
    if (stream != nullptr) {
      cudaStreamDestroy(stream);
    }
  }

  template <typename T>
  T* device_copy(const std::vector<T>& host)
  {
    void* ptr = nullptr;
    EXPECT_EQ(cudaMalloc(&ptr, host.size() * sizeof(T)), cudaSuccess);
    device_allocations.push_back(ptr);
    EXPECT_EQ(cudaMemcpy(ptr, host.data(), host.size() * sizeof(T), cudaMemcpyHostToDevice), cudaSuccess);
    return static_cast<T*>(ptr);
  }

  uint32_t* device_output(unsigned nof_cbs)
  {
    void* ptr = nullptr;
    EXPECT_EQ(cudaMalloc(&ptr, nof_cbs * output_words_per_cb * sizeof(uint32_t)), cudaSuccess);
    device_allocations.push_back(ptr);
    return static_cast<uint32_t*>(ptr);
  }

  void configure(unsigned bg, unsigned Z)
  {
    const unsigned Kb           = (bg == 1) ? 22 : 10;
    const unsigned parity_nodes = (bg == 1) ? 46 : 42;

    nr_ldpc_config_t cfg   = {};
    cfg.base_graph         = static_cast<int>(bg);
    cfg.lifting_size       = static_cast<int>(Z);
    cfg.lifting_set_index  = nr_ldpc_get_lifting_set_index(static_cast<int>(Z));
    cfg.num_info_bits      = static_cast<int>(Kb * Z);
    cfg.num_parity_bits    = static_cast<int>(parity_nodes * Z);
    cfg.max_parity_nodes   = static_cast<int>(parity_nodes);
    cfg.num_codeword_bits  = static_cast<int>((Kb + parity_nodes) * Z);
    cfg.num_filler_bits    = 0;
    cfg.puncture           = true;
    cfg.redundancy_version = 0;

    ldpc_decoder_params_t params;
    ldpc_decoder_params_init(&params);
    params.max_iterations        = 10;
    params.auto_scale            = true;
    params.llr_clamp             = 127.0F;
    params.use_boxplus           = true;
    params.crc_early_termination = false;
    ASSERT_EQ(ldpc_decoder_configure(decoder, &cfg, &params), NR_LDPC_SUCCESS);
  }

  /// Decodes on the device and returns the output words and the average iteration count.
  template <typename Decode>
  decode_outcome run(bool row_skip, unsigned nof_cbs, uint32_t* d_output, Decode&& decode)
  {
    decode_outcome outcome;
    EXPECT_EQ(ldpc_decoder_set_row_skip(row_skip ? 1 : 0), NR_LDPC_SUCCESS);
    EXPECT_EQ(cudaMemset(d_output, 0, nof_cbs * output_words_per_cb * sizeof(uint32_t)), cudaSuccess);
    EXPECT_EQ(decode(), NR_LDPC_SUCCESS);
    EXPECT_EQ(cudaStreamSynchronize(stream), cudaSuccess);
    outcome.words.resize(nof_cbs * output_words_per_cb);
    EXPECT_EQ(
        cudaMemcpy(outcome.words.data(), d_output, outcome.words.size() * sizeof(uint32_t), cudaMemcpyDeviceToHost),
        cudaSuccess);
    outcome.avg_iterations = ldpc_decoder_get_avg_iterations(decoder);
    return outcome;
  }

  /// Noisy codeword LLRs of one codeblock: random information bits, CPU encoder, BPSK over AWGN at the given Es/N0.
  std::vector<float> noisy_codeword(unsigned bg, unsigned Z, float esn0_dB, std::mt19937& rng)
  {
    const unsigned Kb     = (bg == 1) ? 22 : 10;
    const unsigned N_cols = (bg == 1) ? 68 : 52;
    const unsigned K      = Kb * Z;

    dynamic_bit_buffer                      info(K);
    std::uniform_int_distribution<unsigned> bit(0, 1);
    for (unsigned i = 0; i != K; ++i) {
      info.insert(bit(rng), i, 1);
    }
    ldpc_encoder::configuration enc_cfg;
    enc_cfg.base_graph                 = (bg == 1) ? ldpc_base_graph_type::BG1 : ldpc_base_graph_type::BG2;
    enc_cfg.lifting_size               = static_cast<lifting_size_t>(Z);
    auto                       encoder = encoder_factory->create();
    const ldpc_encoder_buffer& encoded = encoder->encode(info, enc_cfg);
    std::vector<uint8_t>       bits(encoded.get_codeblock_length());
    encoded.write_codeblock(bits, 0);

    const float                     noise_var = std::pow(10.0F, -esn0_dB / 10.0F);
    std::normal_distribution<float> noise(0.0F, std::sqrt(noise_var));
    std::vector<float>              llrs(N_cols * Z, 0.0F);
    for (unsigned i = 0; i != bits.size(); ++i) {
      const float y   = (bits[i] ? -1.0F : 1.0F) + noise(rng);
      llrs[2 * Z + i] = std::clamp(2.0F * y / noise_var, -127.0F, 127.0F);
    }
    return llrs;
  }

  ldpc_decoder_handle_t                 decoder = nullptr;
  cudaStream_t                          stream  = nullptr;
  std::shared_ptr<ldpc_encoder_factory> encoder_factory;
  std::vector<void*>                    device_allocations;
};

/// Erases whole parity columns of codeword LLRs: every column from the cut on, or, with a scattered pattern, a random
/// half of the extension columns and all but a few entries of one more.
void erase_parity_columns(std::vector<float>& llrs,
                          unsigned            bg,
                          unsigned            Z,
                          unsigned            cut,
                          bool                scattered,
                          std::mt19937&       rng)
{
  const unsigned                          N_cols    = (bg == 1) ? 68 : 52;
  const unsigned                          first_ext = ((bg == 1) ? 22 : 10) + 4;
  unsigned                                partial   = N_cols;
  std::uniform_int_distribution<unsigned> coin(0, 1);
  if (scattered) {
    partial = std::uniform_int_distribution<unsigned>(first_ext, N_cols - 1)(rng);
  }
  for (unsigned col = first_ext; col != N_cols; ++col) {
    bool erase = scattered ? (coin(rng) != 0) : (col >= cut);
    if (col == partial) {
      // Keep three entries: one nonzero LLR is enough to make the row active.
      for (unsigned z = 3; z != Z; ++z) {
        llrs[col * Z + z] = 0.0F;
      }
      continue;
    }
    if (erase) {
      std::fill(llrs.begin() + col * Z, llrs.begin() + (col + 1) * Z, 0.0F);
    }
  }
}

struct codeword_case {
  unsigned bg;
  unsigned Z;
  unsigned cut;
  bool     scattered;
};

std::string to_string(const codeword_case& c)
{
  return "BG" + std::to_string(c.bg) + "_Z" + std::to_string(c.Z) + (c.scattered ? "_scattered" : "_cut") +
         std::to_string(c.cut);
}

class LdpcDecoderRowSkipCodewordTest : public LdpcDecoderRowSkipTest,
                                       public ::testing::WithParamInterface<codeword_case>
{};

TEST_P(LdpcDecoderRowSkipCodewordTest, OneCodeblockKernelDecodesTheSameBits)
{
  const codeword_case& c       = GetParam();
  const unsigned       N_cols  = (c.bg == 1) ? 68 : 52;
  constexpr unsigned   nof_cbs = 4;
  configure(c.bg, c.Z);

  std::mt19937 rng(0x5a1b + c.Z * 131 + c.cut * 7 + (c.scattered ? 1 : 0));
  for (float esn0_dB : {-2.0F, 0.0F, 2.0F, 5.0F, 10.0F}) {
    SCOPED_TRACE("Es/N0=" + std::to_string(esn0_dB) + " dB");
    std::vector<__half> llrs_half;
    for (unsigned cb = 0; cb != nof_cbs; ++cb) {
      std::vector<float> llrs = noisy_codeword(c.bg, c.Z, esn0_dB, rng);
      erase_parity_columns(llrs, c.bg, c.Z, c.cut, c.scattered, rng);
      for (float llr : llrs) {
        llrs_half.push_back(__float2half(llr));
      }
    }
    ASSERT_EQ(llrs_half.size(), nof_cbs * N_cols * c.Z);
    const __half* d_llrs   = device_copy(llrs_half);
    uint32_t*     d_output = device_output(nof_cbs);
    auto          decode   = [&]() {
      return ldpc_decoder_decode_batch_half(decoder, d_llrs, d_output, static_cast<int>(nof_cbs), stream);
    };

    decode_outcome every_row = run(false, nof_cbs, d_output, decode);
    decode_outcome skipped   = run(true, nof_cbs, d_output, decode);
    EXPECT_EQ(every_row.words, skipped.words);
    EXPECT_EQ(every_row.avg_iterations, skipped.avg_iterations);
  }
}

std::vector<codeword_case> generate_codeword_cases()
{
  std::vector<codeword_case> cases;
  for (unsigned Z : {384U, 104U}) {
    for (unsigned cut : {26U, 27U, 31U, 40U, 68U}) {
      cases.push_back({1, Z, cut, false});
    }
    cases.push_back({1, Z, 0, true});
    for (unsigned cut : {14U, 15U, 20U, 30U, 52U}) {
      cases.push_back({2, Z, cut, false});
    }
    cases.push_back({2, Z, 0, true});
  }
  return cases;
}

INSTANTIATE_TEST_SUITE_P(LdpcDecoderRowSkip,
                         LdpcDecoderRowSkipCodewordTest,
                         ::testing::ValuesIn(generate_codeword_cases()),
                         [](const ::testing::TestParamInfo<codeword_case>& param_info) {
                           return to_string(param_info.param);
                         });

struct rate_matched_case {
  unsigned Q_m;
  float    code_rate;
  /// Redundancy version: from 1 on, the received parity columns start past a gap after the core rows.
  unsigned rv;
};

class LdpcDecoderRowSkipDirectTest : public LdpcDecoderRowSkipTest,
                                     public ::testing::WithParamInterface<rate_matched_case>
{};

TEST_P(LdpcDecoderRowSkipDirectTest, DirectKernelDecodesTheSameBits)
{
  const rate_matched_case& c       = GetParam();
  constexpr unsigned       Z       = 384;
  constexpr unsigned       K       = 22 * Z;
  constexpr int            N_cb    = 66 * Z;
  constexpr unsigned       nof_cbs = 32;
  configure(1, Z);

  // Rate-matched length of every codeblock, a multiple of the modulation order and within the circular buffer.
  unsigned E = static_cast<unsigned>(static_cast<float>(K) / c.code_rate);
  E          = std::min(E - E % c.Q_m, static_cast<unsigned>(N_cb) - static_cast<unsigned>(N_cb) % c.Q_m);

  // Starting position of the redundancy version for BG1 with the full circular buffer (TS 38.212 Table 5.4.2.1-2).
  static constexpr unsigned k0_by_rv[] = {0, 17 * Z, 33 * Z, 56 * Z};
  const int                 k0         = static_cast<int>(k0_by_rv[c.rv]);

  std::mt19937 rng(0xd1ec + c.Q_m * 17 + E + c.rv);
  for (float esn0_dB : {-2.0F, 2.0F, 6.0F}) {
    SCOPED_TRACE("Es/N0=" + std::to_string(esn0_dB) + " dB");
    const float                             noise_var = std::pow(10.0F, -esn0_dB / 10.0F);
    std::normal_distribution<float>         noise(0.0F, std::sqrt(noise_var));
    std::uniform_int_distribution<unsigned> bit(0, 1);

    std::vector<__half>       llrs;
    std::vector<int>          rm_lengths(nof_cbs, static_cast<int>(E));
    std::vector<unsigned int> rm_offsets(nof_cbs);
    for (unsigned cb = 0; cb != nof_cbs; ++cb) {
      rm_offsets[cb] = static_cast<unsigned int>(cb * E);
      for (unsigned i = 0; i != E; ++i) {
        const float y = (bit(rng) ? -1.0F : 1.0F) + noise(rng);
        llrs.push_back(__float2half(std::clamp(2.0F * y / noise_var, -127.0F, 127.0F)));
      }
    }
    const __half*       d_llrs    = device_copy(llrs);
    const int*          d_lengths = device_copy(rm_lengths);
    const unsigned int* d_offsets = device_copy(rm_offsets);
    uint32_t*           d_output  = device_output(nof_cbs);
    auto                decode    = [&]() {
      return ldpc_decoder_decode_batch_half_from_rate_matched(decoder,
                                                              d_llrs,
                                                              d_output,
                                                              static_cast<int>(nof_cbs),
                                                              static_cast<int>(c.Q_m),
                                                              N_cb,
                                                              k0,
                                                              d_lengths,
                                                              d_offsets,
                                                              nullptr,
                                                              0,
                                                              stream);
    };

    decode_outcome every_row = run(false, nof_cbs, d_output, decode);
    decode_outcome skipped   = run(true, nof_cbs, d_output, decode);
    EXPECT_EQ(every_row.words, skipped.words);
    EXPECT_EQ(every_row.avg_iterations, skipped.avg_iterations);
  }
}

INSTANTIATE_TEST_SUITE_P(LdpcDecoderRowSkip,
                         LdpcDecoderRowSkipDirectTest,
                         ::testing::Values(rate_matched_case{2, 0.93F, 0},
                                           rate_matched_case{6, 0.93F, 0},
                                           rate_matched_case{8, 0.93F, 0},
                                           rate_matched_case{6, 0.6F, 0},
                                           rate_matched_case{2, 0.34F, 0},
                                           rate_matched_case{6, 0.93F, 1},
                                           rate_matched_case{6, 0.93F, 2},
                                           rate_matched_case{2, 0.93F, 3},
                                           rate_matched_case{8, 0.6F, 3}),
                         [](const ::testing::TestParamInfo<rate_matched_case>& param_info) {
                           return "Qm" + std::to_string(param_info.param.Q_m) + "_R" +
                                  std::to_string(static_cast<int>(param_info.param.code_rate * 100)) + "_rv" +
                                  std::to_string(param_info.param.rv);
                         });

} // namespace
