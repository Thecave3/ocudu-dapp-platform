// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Latency benchmark of the resident GPU PUSCH codeblock decoder (descramble + rate dematch + LDPC + CRC).
///
/// A transport block is segmented, encoded and rate matched on the host, optionally scrambled, mapped to noisy soft
/// bits and uploaded once as FP16 LLRs. The resident decode path is then driven repeatedly from the device buffer, as
/// the GPU PUSCH demodulator does, and the per-stage CUDA event timings are reported.

#include "pusch_codeblock_decoder_cuda_batch.h"
#include "ocudu/adt/bit_buffer.h"
#include "ocudu/ocuduvec/bit.h"
#include "ocudu/phy/upper/channel_coding/channel_coding_factories.h"
#include "ocudu/phy/upper/channel_coding/ldpc/ldpc_encoder_buffer.h"
#include "ocudu/phy/upper/channel_coding/ldpc/ldpc_segmenter_buffer.h"
#include "ocudu/phy/upper/codeblock_metadata.h"
#include "ocudu/phy/upper/log_likelihood_ratio.h"
#include "ocudu/phy/upper/sequence_generators/sequence_generator_factories.h"
#include "ocudu/ran/pusch/pusch_mcs.h"
#include "ocudu/ran/sch/ldpc_base_graph.h"
#include "ocudu/ran/sch/tbs_calculator.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cuda_fp16.h>
#include <cuda_runtime.h>
#include <getopt.h>
#include <numeric>
#include <random>
#include <string>
#include <vector>

extern "C" int ldpc_decoder_split_read_trace(unsigned long long* out, int max_blocks);

using namespace ocudu;

namespace {

struct options {
  unsigned    nof_prb        = 273;
  unsigned    mcs            = 20;
  std::string mcs_table      = "qam64";
  unsigned    nof_layers     = 4;
  float       snr_db         = 25.0f;
  unsigned    iterations     = 100;
  unsigned    warmup         = 10;
  unsigned    max_ldpc_iters = 6;
  bool        scramble       = true;
  bool        timing         = true;
  unsigned    rv             = 0;
  unsigned    seed           = 1;
  float       llr_scale      = 1.0f;
  std::string algorithm      = "auto";
  bool        rotate_rnti    = false;
  bool        check_export   = false;
};

void usage(const char* prog)
{
  std::printf(
      "Usage: %s [options]\n"
      "  --prb N            PRBs (default 273)\n"
      "  --mcs N            MCS index (default 20)\n"
      "  --mcs-table T      qam64|qam256|qam64LowSe (default qam64)\n"
      "  --layers N         Layers (default 4)\n"
      "  --snr DB           Per-bit BPSK-equivalent SNR of the soft bits (default 25)\n"
      "  --iterations N     Measured decodes (default 100)\n"
      "  --warmup N         Warmup decodes (default 10)\n"
      "  --max-iters N      Max LDPC iterations (default 6)\n"
      "  --no-scramble      Skip scrambling (no descramble in the fused path)\n"
      "  --no-timing        Disable per-stage CUDA event timing (wall clock only)\n"
      "  --rv N             Redundancy version (default 0)\n"
      "  --seed N           RNG seed (default 1)\n"
      "  --llr-scale F      Multiply the true LLRs before FP16 conversion (default 1)\n"
      "  --algorithm A      auto|boxplus|min_sum (default auto)\n"
      "  --rotate-rnti      Use a different RNTI every decode (regenerates the scrambling sequence; decodes fail)\n"
      "  --check-export     After the loop, export the resident soft bits and compare with the host dematcher\n",
      prog);
}

struct stat_series {
  std::vector<float> v;
  void               add(float x) { v.push_back(x); }
  float              mean() const { return v.empty() ? 0.0f : std::accumulate(v.begin(), v.end(), 0.0f) / v.size(); }
  float              pct(float p) const
  {
    if (v.empty()) {
      return 0.0f;
    }
    std::vector<float> s = v;
    std::sort(s.begin(), s.end());
    size_t idx = std::min<size_t>(s.size() - 1, static_cast<size_t>(p * (s.size() - 1) + 0.5f));
    return s[idx];
  }
  float min() const { return v.empty() ? 0.0f : *std::min_element(v.begin(), v.end()); }
  float max() const { return v.empty() ? 0.0f : *std::max_element(v.begin(), v.end()); }
};

void print_row(const char* name, const stat_series& s)
{
  std::printf("%-22s %9.1f %9.1f %9.1f %9.1f %9.1f\n", name, s.min(), s.mean(), s.pct(0.5f), s.pct(0.9f), s.max());
}

} // namespace

int main(int argc, char** argv)
{
  options                    opt;
  static const struct option long_opts[] = {{"prb", required_argument, nullptr, 'p'},
                                            {"mcs", required_argument, nullptr, 'm'},
                                            {"mcs-table", required_argument, nullptr, 't'},
                                            {"layers", required_argument, nullptr, 'l'},
                                            {"snr", required_argument, nullptr, 's'},
                                            {"iterations", required_argument, nullptr, 'i'},
                                            {"warmup", required_argument, nullptr, 'w'},
                                            {"max-iters", required_argument, nullptr, 'x'},
                                            {"no-scramble", no_argument, nullptr, 'S'},
                                            {"no-timing", no_argument, nullptr, 'T'},
                                            {"rv", required_argument, nullptr, 'r'},
                                            {"seed", required_argument, nullptr, 'e'},
                                            {"llr-scale", required_argument, nullptr, 'c'},
                                            {"algorithm", required_argument, nullptr, 'a'},
                                            {"rotate-rnti", no_argument, nullptr, 'R'},
                                            {"check-export", no_argument, nullptr, 'X'},
                                            {"help", no_argument, nullptr, 'h'},
                                            {nullptr, 0, nullptr, 0}};
  int                        c;
  while ((c = getopt_long(argc, argv, "h", long_opts, nullptr)) != -1) {
    switch (c) {
      case 'p':
        opt.nof_prb = std::strtoul(optarg, nullptr, 10);
        break;
      case 'm':
        opt.mcs = std::strtoul(optarg, nullptr, 10);
        break;
      case 't':
        opt.mcs_table = optarg;
        break;
      case 'l':
        opt.nof_layers = std::strtoul(optarg, nullptr, 10);
        break;
      case 's':
        opt.snr_db = std::strtof(optarg, nullptr);
        break;
      case 'i':
        opt.iterations = std::strtoul(optarg, nullptr, 10);
        break;
      case 'w':
        opt.warmup = std::strtoul(optarg, nullptr, 10);
        break;
      case 'x':
        opt.max_ldpc_iters = std::strtoul(optarg, nullptr, 10);
        break;
      case 'S':
        opt.scramble = false;
        break;
      case 'T':
        opt.timing = false;
        break;
      case 'r':
        opt.rv = std::strtoul(optarg, nullptr, 10);
        break;
      case 'e':
        opt.seed = std::strtoul(optarg, nullptr, 10);
        break;
      case 'c':
        opt.llr_scale = std::strtof(optarg, nullptr);
        break;
      case 'a':
        opt.algorithm = optarg;
        break;
      case 'R':
        opt.rotate_rnti = true;
        break;
      case 'X':
        opt.check_export = true;
        break;
      default:
        usage(argv[0]);
        return (c == 'h') ? 0 : 1;
    }
  }

  // The decoder reads the timing switch from the environment in its constructor.
  setenv("OCUDU_PUSCH_ACCELERATION_TIMING", opt.timing ? "1" : "0", 1);

  pusch_mcs_table table = pusch_mcs_table::qam64;
  if (opt.mcs_table == "qam256") {
    table = pusch_mcs_table::qam256;
  } else if (opt.mcs_table == "qam64LowSe") {
    table = pusch_mcs_table::qam64LowSe;
  }

  // Normal CP, 14 symbols, Type-1 DM-RS on two symbols with two CDM groups without data, as the pipeline test uses.
  constexpr unsigned  nof_ofdm_symbols = 14;
  constexpr unsigned  nof_dmrs_symbols = 2;
  constexpr unsigned  nof_dmrs_re_prb  = 6 * nof_dmrs_symbols * 2;
  sch_mcs_description mcs_descr        = pusch_mcs_get_config(table, opt.mcs, false, false);

  tbs_calculator_configuration tbs_config = {};
  tbs_config.mcs_descr                    = mcs_descr;
  tbs_config.n_prb                        = opt.nof_prb;
  tbs_config.nof_layers                   = opt.nof_layers;
  tbs_config.nof_symb_sh                  = nof_ofdm_symbols;
  tbs_config.nof_dmrs_prb                 = nof_dmrs_re_prb;
  const unsigned tbs_bits                 = tbs_calculator_calculate(tbs_config).to_bits().value();
  const unsigned tbs_bytes                = tbs_bits / 8;

  const ldpc_base_graph_type bg =
      get_ldpc_base_graph(mcs_descr.get_normalised_target_code_rate(), units::bits(tbs_bits));
  const modulation_scheme mod            = mcs_descr.modulation;
  const unsigned          nof_re         = opt.nof_prb * (12 * nof_ofdm_symbols - nof_dmrs_re_prb);
  const unsigned          nof_ch_symbols = nof_re * opt.nof_layers;

  std::shared_ptr<crc_calculator_factory> crc_factory = create_crc_calculator_factory_sw("auto");
  auto                                    seg_factory = create_ldpc_segmenter_tx_factory_sw(crc_factory);
  auto                                    enc_factory = create_ldpc_encoder_factory_sw("auto");
  auto                                    rm_factory  = create_ldpc_rate_matcher_factory_sw();
  auto                                    dem_factory = create_ldpc_rate_dematcher_factory_sw("auto");
  auto                                    prg_factory = create_pseudo_random_generator_sw_factory();
  if (!crc_factory || !seg_factory || !enc_factory || !rm_factory || !dem_factory || !prg_factory) {
    std::fprintf(stderr, "Failed to create software factories.\n");
    return 1;
  }
  auto segmenter    = seg_factory->create();
  auto encoder      = enc_factory->create();
  auto rate_matcher = rm_factory->create();
  auto prg          = prg_factory->create();

  segmenter_config seg_cfg = {.transport_block_size = units::bytes(tbs_bytes),
                              .base_graph           = bg,
                              .rv                   = opt.rv,
                              .mod                  = mod,
                              .Nref                 = 0,
                              .nof_layers           = opt.nof_layers,
                              .nof_ch_symbols       = nof_ch_symbols};

  std::mt19937         rgen(opt.seed);
  std::vector<uint8_t> transport_block(tbs_bytes);
  std::generate(transport_block.begin(), transport_block.end(), [&]() { return static_cast<uint8_t>(rgen() & 0xff); });

  const ldpc_segmenter_buffer& seg_buffer = segmenter->new_transmission(seg_cfg);
  const unsigned               nof_cbs    = seg_buffer.get_nof_codeblocks();
  const unsigned               cw_length  = seg_buffer.get_cw_length().value();

  std::vector<uint8_t>                                  codeword(cw_length);
  std::vector<codeblock_metadata::cb_specific_metadata> cb_specific(nof_cbs);
  codeblock_metadata::tb_common_metadata                tb_common = {};
  {
    span<uint8_t> cw_view(codeword);
    for (unsigned i_cb = 0; i_cb != nof_cbs; ++i_cb) {
      codeblock_metadata metadata = seg_buffer.get_cb_metadata(i_cb);
      tb_common                   = metadata.tb_common;
      cb_specific[i_cb]           = metadata.cb_specific;

      dynamic_bit_buffer message(seg_buffer.get_segment_length().value());
      seg_buffer.read_codeblock(message, transport_block, i_cb);
      ldpc_encoder::configuration cfg_enc  = {.base_graph   = metadata.tb_common.base_graph,
                                              .lifting_size = metadata.tb_common.lifting_size};
      const ldpc_encoder_buffer&  enc_buff = encoder->encode(message, cfg_enc);
      unsigned                    rm_len   = seg_buffer.get_rm_length(i_cb);
      dynamic_bit_buffer          rm_bits(rm_len);
      rate_matcher->rate_match(rm_bits, enc_buff, metadata);
      ocuduvec::bit_unpack(cw_view.first(rm_len), rm_bits);
      cw_view = cw_view.last(cw_view.size() - rm_len);
    }
  }

  // Scrambling: c_init = n_RNTI * 2^15 + q * 2^14 + n_ID.
  const uint16_t rnti = 0x1234;
  const uint16_t n_id = 1;
  if (opt.scramble) {
    prg->init((static_cast<unsigned>(rnti) << 15) + n_id);
    prg->apply_xor(codeword, codeword);
  }

  // Soft bits: BPSK-equivalent AWGN at the requested SNR, true LLR = 2y/sigma^2.
  const float                     sigma2 = std::pow(10.0f, -opt.snr_db / 10.0f);
  std::normal_distribution<float> noise(0.0f, std::sqrt(sigma2));
  std::vector<__half>             llrs_half(cw_length);
  for (unsigned i = 0; i != cw_length; ++i) {
    float y      = (codeword[i] ? -1.0f : 1.0f) + noise(rgen);
    float llr    = 2.0f * y / sigma2 * opt.llr_scale;
    llrs_half[i] = __float2half(llr);
  }

  void* d_llrs = nullptr;
  if (cudaMalloc(&d_llrs, cw_length * sizeof(__half)) != cudaSuccess ||
      cudaMemcpy(d_llrs, llrs_half.data(), cw_length * sizeof(__half), cudaMemcpyHostToDevice) != cudaSuccess) {
    std::fprintf(stderr, "Failed to upload the soft bits.\n");
    return 1;
  }

  pusch_codeblock_decoder_cuda_batch::sch_crc crcs;
  crcs.crc16   = crc_factory->create(crc_generator_poly::CRC16);
  crcs.crc24A  = crc_factory->create(crc_generator_poly::CRC24A);
  crcs.crc24B  = crc_factory->create(crc_generator_poly::CRC24B);
  auto decoder = std::make_unique<pusch_codeblock_decoder_cuda_batch>(dem_factory->create(), std::move(crcs), 0);
  decoder->set_ldpc_decoder_algorithm(opt.algorithm);

  pusch_codeblock_decoder_cuda_batch::scrambling_config scr_cfg = {};
  scr_cfg.n_rnti                                                = rnti;
  scr_cfg.n_id                                                  = n_id;
  scr_cfg.q                                                     = 0;
  scr_cfg.n_s                                                   = 0;
  scr_cfg.bit_offset                                            = 0;

  const crc_generator_poly cb_crc_poly = (nof_cbs > 1)       ? crc_generator_poly::CRC24B
                                         : (tbs_bits > 3824) ? crc_generator_poly::CRC24A
                                                             : crc_generator_poly::CRC16;

  std::printf("PRB=%u MCS=%u (%s) layers=%u mod=%s R=%.3f TBS=%u bits BG%d Z=%u CBs=%u E=%u..%u F=%u cw=%u snr=%.1f "
              "scramble=%d algo=%s\n",
              opt.nof_prb,
              opt.mcs,
              opt.mcs_table.c_str(),
              opt.nof_layers,
              to_string(mod).c_str(),
              mcs_descr.get_normalised_target_code_rate(),
              tbs_bits,
              (bg == ldpc_base_graph_type::BG1) ? 1 : 2,
              static_cast<unsigned>(tb_common.lifting_size),
              nof_cbs,
              cb_specific.front().rm_length,
              cb_specific.back().rm_length,
              cb_specific.front().nof_filler_bits,
              cw_length,
              opt.snr_db,
              opt.scramble ? 1 : 0,
              opt.algorithm.c_str());

  std::vector<uint8_t> tb_out(tbs_bytes);
  stat_series          wall, e2e, dematch, ldpc, crc, d2h, iters;
  unsigned             nof_ok = 0, nof_bad_payload = 0;
  const unsigned       total = opt.warmup + opt.iterations;
  for (unsigned it = 0; it != total; ++it) {
    std::fill(tb_out.begin(), tb_out.end(), 0);
    if (opt.rotate_rnti) {
      scr_cfg.n_rnti = static_cast<uint16_t>(rnti + 1 + it);
    }
    auto t0     = std::chrono::steady_clock::now();
    auto result = decoder->decode_resident_softbits(d_llrs,
                                                    cw_length,
                                                    opt.scramble ? &scr_cfg : nullptr,
                                                    tb_common,
                                                    cb_specific,
                                                    tb_out,
                                                    cb_crc_poly,
                                                    opt.max_ldpc_iters,
                                                    nullptr,
                                                    -1);
    auto t1     = std::chrono::steady_clock::now();
    if (it < opt.warmup) {
      continue;
    }
    wall.add(std::chrono::duration<float, std::micro>(t1 - t0).count());
    iters.add(static_cast<float>(result.nof_iterations));
    if (result.tb_crc_ok) {
      ++nof_ok;
      if (std::memcmp(tb_out.data(), transport_block.data(), tbs_bytes) != 0) {
        ++nof_bad_payload;
      }
    }
    if (opt.timing) {
      const auto& ts = decoder->get_last_timing_stats();
      e2e.add(ts.total_e2e_us);
      dematch.add(ts.rate_dematch_us);
      ldpc.add(ts.ldpc_decode_us);
      crc.add(ts.crc_check_us);
      d2h.add(ts.d2h_transfer_us);
    }
  }

  std::printf("TB CRC ok: %u/%u  (payload mismatches: %u)  avg LDPC iterations: %.2f\n",
              nof_ok,
              opt.iterations,
              nof_bad_payload,
              iters.mean());
  std::printf("%-22s %9s %9s %9s %9s %9s\n", "stage (us)", "min", "mean", "p50", "p90", "max");
  print_row("wall (host call)", wall);
  if (opt.timing) {
    print_row("gpu e2e (events)", e2e);
    print_row("  seqgen+flag+meta", dematch);
    print_row("  ldpc (+dematch)", ldpc);
    print_row("  tb crc / deseg", crc);
    print_row("  d2h", d2h);
  }

  if (opt.check_export) {
    // Export the resident soft bits of the last decode and compare with what the host dematcher produces from the
    // same soft bits (descrambled on the host when scrambling is on).
    std::vector<log_likelihood_ratio> host_llrs(cw_length);
    for (unsigned i = 0; i != cw_length; ++i) {
      const float lim = static_cast<float>(log_likelihood_ratio::max().to_int());
      float       v   = __half2float(llrs_half[i]) * 4.0f;
      v               = std::max(-lim, std::min(lim, v));
      host_llrs[i]    = log_likelihood_ratio(static_cast<int8_t>(std::lround(v)));
    }
    if (opt.scramble) {
      prg->init((static_cast<unsigned>(scr_cfg.n_rnti) << 15) + n_id);
      prg->apply_xor(host_llrs, host_llrs);
    }
    auto                                           host_dematcher = dem_factory->create();
    const unsigned                                 N_full         = cb_specific.front().full_length;
    std::vector<std::vector<log_likelihood_ratio>> host_buffers(nof_cbs, std::vector<log_likelihood_ratio>(N_full));
    std::vector<std::vector<log_likelihood_ratio>> exported(
        nof_cbs, std::vector<log_likelihood_ratio>(N_full, log_likelihood_ratio(77)));
    std::vector<span<log_likelihood_ratio>> exported_spans;
    unsigned                                cw_offset = 0;
    for (unsigned cb = 0; cb != nof_cbs; ++cb) {
      codeblock_metadata md = {};
      md.tb_common          = tb_common;
      md.cb_specific        = cb_specific[cb];
      host_dematcher->rate_dematch(
          host_buffers[cb],
          span<const log_likelihood_ratio>(host_llrs).subspan(cw_offset, cb_specific[cb].rm_length),
          true,
          md);
      cw_offset += cb_specific[cb].rm_length;
      exported_spans.emplace_back(exported[cb]);
    }
    auto t_exp0 = std::chrono::steady_clock::now();
    bool ok     = decoder->export_resident_softbits(exported_spans);
    std::printf("export wall time: %.1f us\n",
                std::chrono::duration<float, std::micro>(std::chrono::steady_clock::now() - t_exp0).count());
    unsigned mismatches = 0;
    int      max_diff   = 0;
    for (unsigned cb = 0; ok && cb != nof_cbs; ++cb) {
      for (unsigned i = 0; i != N_full; ++i) {
        int diff = std::abs(exported[cb][i].to_int() - host_buffers[cb][i].to_int());
        max_diff = std::max(max_diff, diff);
        if (diff > 1)
          ++mismatches;
      }
    }
    std::printf("export: %s, mismatches(>1 LSB): %u of %u, max diff %d\n",
                ok ? "ok" : "FAILED",
                mismatches,
                nof_cbs * N_full,
                max_diff);
  }

  if (std::getenv("OCUDU_LDPC_SPLIT_TRACE") != nullptr) {
    std::vector<unsigned long long> tr(128 * 8);
    int                             nb        = ldpc_decoder_split_read_trace(tr.data(), 128);
    int                             nof_pairs = static_cast<int>((nof_cbs + 1) / 2);
    if (nb > nof_pairs)
      nb = nof_pairs;
    const char* names[] = {"start->prefill",
                           "prefill->loaded",
                           "loaded->iter0",
                           "iter0->crc0",
                           "crc0->hard",
                           "hard->tbfold",
                           "tbfold->combined"};
    std::printf("split kernel trace (last launch, us): per-phase mean over %d blocks, and block span\n", nb);
    for (int k = 0; k < 7; ++k) {
      double acc = 0;
      for (int bI = 0; bI < nb; ++bI)
        acc += static_cast<double>(tr[bI * 8 + k + 1] - tr[bI * 8 + k]) / 1000.0;
      std::printf("  %-16s %7.1f\n", names[k], acc / nb);
    }
    unsigned long long t0 = ~0ull, t1 = 0;
    for (int bI = 0; bI < nb; ++bI) {
      t0 = std::min(t0, tr[bI * 8]);
      t1 = std::max(t1, tr[bI * 8 + 7]);
    }
    double max_block = 0;
    for (int bI = 0; bI < nb; ++bI)
      max_block = std::max(max_block, (tr[bI * 8 + 7] - tr[bI * 8]) / 1000.0);
    std::printf("  first start -> last end: %.1f us, longest block: %.1f us\n", (t1 - t0) / 1000.0, max_block);
  }

  cudaFree(d_llrs);
  return (nof_ok == opt.iterations) ? 0 : 2;
}
