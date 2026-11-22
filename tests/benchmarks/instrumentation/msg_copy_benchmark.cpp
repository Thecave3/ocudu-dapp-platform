// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Micro-benchmark of the hooks of seam msg.copy: the unarmed hook, and the builder of a copy while armed, for
/// octets that the layer holds (RRC) and for a PDU that the builder packs (F1AP, NGAP, E1AP, XnAP).

#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include "ocudu/instrumentation/seams/seam_msg_copy.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>

using namespace ocudu;
using namespace seams;

namespace {

uint64_t nof_repetitions = 2000000;

struct discard_visitor final : seam_record_visitor {
  void     on_record(const seam_record_header&, span<const uint8_t>) noexcept override { ++count; }
  uint64_t count = 0;
};

volatile uint64_t result_sink;

__attribute__((noinline)) uint64_t host_work(uint64_t x)
{
  x ^= x << 13U;
  x ^= x >> 7U;
  x ^= x << 17U;
  return x;
}

/// Builder of the RRC hook: the octets are those of the PDU that the RRC holds.
__attribute__((noinline)) void copy_octets(const byte_buffer& pdu)
{
  msg_copy_record record;
  reset_msg_copy(record, msg_copy_record::interface_rrc, msg_copy_record::direction_outgoing);
  record.valid = msg_copy_record::valid_cu_cp_ue_index;
  set_msg_copy_octets(record, pdu);
  emit(record);
}

/// Builder of the hooks of the application protocols: the PDU is packed for the copy.
__attribute__((noinline)) void copy_pdu(const asn1::f1ap::f1ap_pdu_c& pdu)
{
  msg_copy_record record;
  reset_msg_copy(record, msg_copy_record::interface_f1ap, msg_copy_record::direction_outgoing);
  if (set_msg_copy_procedure(record, pdu) and pack_msg_copy_octets(record, pdu)) {
    emit(record);
  }
}

__attribute__((noinline)) uint64_t loop_without_hook(uint64_t n)
{
  uint64_t x = 88172645463325252ULL;
  for (uint64_t i = 0; i != n; ++i) {
    x = host_work(x);
  }
  return x;
}

__attribute__((noinline)) uint64_t loop_with_hook(uint64_t n, const asn1::f1ap::f1ap_pdu_c& pdu)
{
  uint64_t x = 88172645463325252ULL;
  for (uint64_t i = 0; i != n; ++i) {
    x = host_work(x);
    OCUDU_SEAM(msg_copy, copy_pdu(pdu));
  }
  return x;
}

template <typename Func>
double best_ns_per_iteration(uint64_t n, Func&& func)
{
  double best = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    const auto     start = std::chrono::steady_clock::now();
    const uint64_t out   = func(n);
    const auto     stop  = std::chrono::steady_clock::now();
    result_sink          = out;
    best = std::min(best, std::chrono::duration<double, std::nano>(stop - start).count() / static_cast<double>(n));
  }
  return best;
}

/// Armed cost per copy: the ring is drained between batches, outside the measured interval.
template <typename Emit>
double armed_ns_per_copy(uint64_t n, Emit&& emit_one)
{
  seam_registry&  registry = seam_registry::instance();
  const uint64_t  batch    = seam_registry::descriptors()[static_cast<size_t>(seam_id::msg_copy)].ring_capacity / 2;
  discard_visitor visitor;
  double          best = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    std::chrono::nanoseconds elapsed{0};
    uint64_t                 done = 0;
    while (done < n) {
      const auto start = std::chrono::steady_clock::now();
      for (uint64_t i = 0; i != batch; ++i) {
        emit_one();
      }
      elapsed += std::chrono::steady_clock::now() - start;
      done += batch;
      registry.drain(seam_id::msg_copy, visitor);
    }
    best = std::min(best, static_cast<double>(elapsed.count()) / static_cast<double>(done));
  }
  return best;
}

/// F1AP UL RRC Message Transfer with an RRC container of the given size, as the CU-CP receives it.
asn1::f1ap::f1ap_pdu_c make_ul_rrc_message_transfer(size_t container_bytes)
{
  asn1::f1ap::f1ap_pdu_c pdu;
  pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_UL_RRC_MSG_TRANSFER);
  auto& msg              = pdu.init_msg().value.ul_rrc_msg_transfer();
  msg->gnb_cu_ue_f1ap_id = 1;
  msg->gnb_du_ue_f1ap_id = 2;
  msg->srb_id            = 1;
  std::vector<uint8_t> container(container_bytes, 0x5a);
  msg->rrc_container = byte_buffer::create(container).value();
  return pdu;
}

} // namespace

int main(int argc, char** argv)
{
  int opt = 0;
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
  seam_registry& registry = seam_registry::instance();

  const auto   pdu  = make_ul_rrc_message_transfer(200);
  const double base = best_ns_per_iteration(nof_repetitions * 10, [](uint64_t n) { return loop_without_hook(n); });
  const double unarmed =
      best_ns_per_iteration(nof_repetitions * 10, [&pdu](uint64_t n) { return loop_with_hook(n, pdu); });

  if (not registry.arm(seam_id::msg_copy)) {
    return 1;
  }
  std::printf("Seam msg.copy, best of 7 runs, nanoseconds per message\n");
  std::printf("  host loop without hook                       : %9.3f\n", base);
  std::printf("  host loop with unarmed hook                  : %9.3f  (hook: %+.3f)\n", unarmed, unarmed - base);
  for (const size_t bytes : {64U, 512U, 2048U, 8128U, 9000U}) {
    std::vector<uint8_t> octets(bytes, 0xa5);
    const auto           message = byte_buffer::create(octets).value();
    const double         copy    = armed_ns_per_copy(nof_repetitions / 10, [&message]() { copy_octets(message); });
    std::printf("  armed, RRC copy of %5zu octets%s       : %9.3f\n",
                bytes,
                bytes > 8128 ? " (truncated)" : "            ",
                copy);
  }
  for (const size_t bytes : {20U, 200U, 2000U}) {
    const auto   transfer = make_ul_rrc_message_transfer(bytes);
    const double packed   = armed_ns_per_copy(nof_repetitions / 10, [&transfer]() { copy_pdu(transfer); });
    std::printf("  armed, F1AP UL RRC Message Transfer, %4zu-octet container, packed: %9.3f\n", bytes, packed);
  }
  registry.disarm(seam_id::msg_copy);
  return 0;
}
