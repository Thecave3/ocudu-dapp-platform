// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "lib/scheduler/slot_control/slot_cell_control_impl.h"
#include "llc_test_doubles.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include <condition_variable>
#include <gtest/gtest.h>
#include <initializer_list>
#include <map>
#include <mutex>

namespace ocudu {
namespace llc {

/// Encodes a value of the E2SM-LLC codec.
template <class T>
std::vector<uint8_t> pack(const T& value)
{
  byte_buffer               buffer;
  asn1::bit_ref             bref(buffer);
  const asn1::OCUDUASN_CODE code = value.pack(bref);
  EXPECT_EQ(code, asn1::OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Decodes a value of the E2SM-LLC codec.
template <class T>
bool unpack(T& value, span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return false;
  }
  asn1::cbit_ref bref(buffer.value());
  return value.unpack(bref) == asn1::OCUDUASN_SUCCESS;
}

inline std::vector<uint8_t> pack_control_header(int64_t style, uint32_t action)
{
  asn1::e2sm_llc::e2sm_llc_ctrl_hdr_s header;
  header.ric_style_type     = style;
  header.ric_ctrl_action_id = action;
  return pack(header);
}

inline std::vector<uint8_t> pack_lc_handling(const asn1::e2sm_llc::lc_handling_ctrl_s& control)
{
  asn1::e2sm_llc::e2sm_llc_ctrl_msg_s message;
  message.ctrl_type        = asn1::e2sm_llc::e2sm_llc_ctrl_msg_s::ctrl_type_e::lc_handling_ctrl;
  message.lc_handling_ctrl = control;
  return pack(message);
}

/// States the cell of a UE in the cell-RNTI of its identifier.
inline void set_cell(asn1::e2sm::ue_id_c& ue_id, std::array<uint8_t, 3> plmn, uint64_t nci, uint16_t rnti = 0x4601)
{
  auto* cell_rnti   = new asn1::e2sm::cell_rnti_s();
  cell_rnti->c_rnti = rnti;
  cell_rnti->cell_global_id.set(asn1::e2sm::cgi_c::types::nr_cgi);
  cell_rnti->cell_global_id.nr_cgi().plmn_id.from_number((static_cast<uint32_t>(plmn[0]) << 16U) |
                                                         (static_cast<uint32_t>(plmn[1]) << 8U) | plmn[2]);
  cell_rnti->cell_global_id.nr_cgi().nr_cell_id.from_number(nci);
  ue_id.gnb_du_ue_id().cell_rnti = asn1::copy_ptr<asn1::e2sm::cell_rnti_s>(cell_rnti);
}

/// Logical Channel Handling Control of one UE: channels to add from one slot and channels to release from another.
inline asn1::e2sm_llc::lc_handling_ctrl_s hold(uint64_t                           gnb_cu_ue_f1ap_id,
                                               std::initializer_list<uint8_t>     to_add,
                                               const asn1::e2sm_llc::slot_info_s& add_from,
                                               std::initializer_list<uint8_t>     to_release,
                                               const asn1::e2sm_llc::slot_info_s& release_from)
{
  asn1::e2sm_llc::lc_handling_ctrl_s control;
  control.lc_ue_id_list.emplace_back();
  control.lc_ue_id_list.back().ue_id = du_ue_id(gnb_cu_ue_f1ap_id);
  for (const uint8_t lcid : to_add) {
    control.lc_ue_id_list.back().lc_cont_by_near_rt_ric_to_add_list.push_back({lcid, add_from});
  }
  for (const uint8_t lcid : to_release) {
    control.lc_ue_id_list.back().lc_cont_by_near_rt_ric_to_rel_list.push_back({lcid, release_from});
  }
  return control;
}

/// Appends the UEs of a control to another.
inline void append(asn1::e2sm_llc::lc_handling_ctrl_s& control, const asn1::e2sm_llc::lc_handling_ctrl_s& more)
{
  control.lc_ue_id_list.insert(control.lc_ue_id_list.end(), more.lc_ue_id_list.begin(), more.lc_ue_id_list.end());
}

/// Collector of the outcome of one control.
class control_waiter
{
public:
  void set(control_outcome&& outcome)
  {
    std::lock_guard<std::mutex> lock(mutex);
    ++nof_calls;
    result = std::move(outcome);
    ready  = true;
    changed.notify_all();
  }

  bool done()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return ready;
  }

  bool wait_for(std::chrono::milliseconds timeout)
  {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, timeout, [this]() { return ready; });
  }

  control_outcome take()
  {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(nof_calls, 1U) << "A control is answered once";
    return result;
  }

private:
  std::mutex              mutex;
  std::condition_variable changed;
  bool                    ready     = false;
  unsigned                nof_calls = 0;
  control_outcome         result;
};

/// Actuation that the scripted scheduler applied, with its slot.
struct applied_actuation {
  slot_point_extended slot;
  slot_actuation      actuation;
};

/// \brief Scheduler side of the slot mailbox, as a test plays it: it applies delegations to a table of its own.
///
/// Any logical channel of any UE can be delegated, except the one that the test tells it to refuse.
class scripted_scheduler final : public slot_actuation_handler
{
public:
  slot_actuation_result apply(const slot_actuation& actuation) noexcept override
  {
    if (actuation.kind != slot_actuation_kind::lc_delegation) {
      return slot_actuation_result::applied;
    }
    const lc_delegation_actuation& delegation = actuation.lc_delegation;
    for (unsigned i = 0; i != delegation.nof_ues; ++i) {
      if (refuse_lcid != 0 and ((delegation.ues[i].dl_lcids_to_add >> refuse_lcid) & 1U) != 0) {
        return slot_actuation_result::discarded;
      }
    }
    for (unsigned i = 0; i != delegation.nof_ues; ++i) {
      uint64_t& lcids = delegations[delegation.ues[i].ue_index];
      lcids           = (lcids | delegation.ues[i].dl_lcids_to_add) & ~delegation.ues[i].dl_lcids_to_release;
    }
    applied.push_back({now, actuation});
    return slot_actuation_result::applied;
  }

  void capture(slot_actuation_kind, slot_actuation&) noexcept override {}

  /// Delegated logical channels of a UE.
  uint64_t delegated(unsigned ue_index) const
  {
    const auto it = delegations.find(static_cast<uint16_t>(ue_index));
    return it != delegations.end() ? it->second : 0;
  }

  /// Slot that the scheduler decides. The test sets it before it runs the slot.
  slot_point_extended            now;
  std::vector<applied_actuation> applied;
  /// LCID that the scheduler takes for one that is not a data radio bearer of its UE. Zero for none.
  unsigned                     refuse_lcid = 0;
  std::map<uint16_t, uint64_t> delegations;
};

} // namespace llc
} // namespace ocudu
