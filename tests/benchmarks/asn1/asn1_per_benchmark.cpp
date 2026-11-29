// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Benchmark of the PER helpers that every ASN.1 packer of the stack shares: unconstrained lengths, octet
/// strings and the open types of the application protocols.
///
/// Measures the packing and the unpacking of octet strings of common sizes and of an F1AP DL RRC Message Transfer,
/// which carries an RRC container in an open type.

#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <vector>

using namespace ocudu;
using namespace asn1;

namespace {

/// Keeps the result of the measured calls alive.
volatile uint64_t result_sink;

std::vector<uint8_t> make_octets(size_t nof_octets)
{
  std::vector<uint8_t> octets(nof_octets);
  for (size_t i = 0; i != nof_octets; ++i) {
    octets[i] = static_cast<uint8_t>((i * 31U) ^ (i >> 8U));
  }
  return octets;
}

/// Returns the mean time of one call in nanoseconds, the best of a few runs.
template <typename Func>
double measure(uint64_t nof_repetitions, Func&& func)
{
  double best = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    const auto start = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i != nof_repetitions; ++i) {
      func();
    }
    const auto stop = std::chrono::steady_clock::now();
    best            = std::min(
        best, std::chrono::duration<double, std::nano>(stop - start).count() / static_cast<double>(nof_repetitions));
  }
  return best;
}

void report(const char* name, size_t bytes, double pack_ns, double unpack_ns)
{
  std::printf("%-34s| %6zu | %10.1f | %10.1f |\n", name, bytes, pack_ns, unpack_ns);
}

void benchmark_octet_string(uint64_t nof_repetitions, size_t nof_octets)
{
  const std::vector<uint8_t> octets = make_octets(nof_octets);
  unbounded_octstring<true>  str;
  str.from_bytes(octets);
  byte_buffer packed;
  {
    bit_ref bref(packed);
    if (str.pack(bref) != OCUDUASN_SUCCESS) {
      std::exit(1);
    }
  }
  const double pack_ns   = measure(nof_repetitions, [&str]() {
    byte_buffer buffer;
    bit_ref     bref(buffer);
    result_sink = static_cast<uint64_t>(str.pack(bref)) + buffer.length();
  });
  const double unpack_ns = measure(nof_repetitions, [&packed]() {
    cbit_ref                  bref(packed);
    unbounded_octstring<true> out;
    result_sink = static_cast<uint64_t>(out.unpack(bref)) + out.length();
  });
  char         name[64];
  std::snprintf(name, sizeof(name), "octet string, %zu octets", nof_octets);
  report(name, static_cast<size_t>(packed.length()), pack_ns, unpack_ns);
}

void benchmark_dl_rrc_message_transfer(uint64_t nof_repetitions, size_t container_octets)
{
  const std::vector<uint8_t> octets = make_octets(container_octets);
  f1ap::f1ap_pdu_c           pdu;
  pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_DL_RRC_MSG_TRANSFER);
  f1ap::dl_rrc_msg_transfer_s& transfer = pdu.init_msg().value.dl_rrc_msg_transfer();
  transfer->gnb_cu_ue_f1ap_id           = 41;
  transfer->gnb_du_ue_f1ap_id           = 7;
  transfer->srb_id                      = 1;
  transfer->rrc_container.from_bytes(octets);
  byte_buffer packed;
  {
    bit_ref bref(packed);
    if (asn1::pack(bref, pdu) != OCUDUASN_SUCCESS) {
      std::exit(1);
    }
  }
  const double pack_ns   = measure(nof_repetitions, [&pdu]() {
    byte_buffer buffer;
    bit_ref     bref(buffer);
    result_sink = static_cast<uint64_t>(asn1::pack(bref, pdu)) + buffer.length();
  });
  const double unpack_ns = measure(nof_repetitions, [&packed]() {
    cbit_ref         bref(packed);
    f1ap::f1ap_pdu_c out;
    result_sink = static_cast<uint64_t>(asn1::unpack(out, bref));
  });
  char         name[64];
  std::snprintf(name, sizeof(name), "F1AP DL RRC transfer, %zu octets", container_octets);
  report(name, static_cast<size_t>(packed.length()), pack_ns, unpack_ns);
}

} // namespace

int main(int argc, char** argv)
{
  uint64_t nof_repetitions = 200000;
  int      opt             = 0;
  while ((opt = getopt(argc, argv, "R:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtoull(optarg, nullptr, 10);
        break;
      default:
        std::printf("Usage: %s [-R repetitions]\n", argv[0]);
        return 0;
    }
  }

  std::printf("PER helpers, %llu repetitions, best of 7 runs\n", static_cast<unsigned long long>(nof_repetitions));
  std::printf("%-34s| %6s | %10s | %10s |\n", "Message", "bytes", "pack ns", "unpack ns");
  for (size_t nof_octets : {16U, 100U, 1500U, 9000U}) {
    benchmark_octet_string(nof_repetitions, nof_octets);
  }
  for (size_t nof_octets : {40U, 300U, 2000U}) {
    benchmark_dl_rrc_message_transfer(nof_repetitions, nof_octets);
  }
  return 0;
}
