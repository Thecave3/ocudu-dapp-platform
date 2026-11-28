// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_l2_aggregator.h"
#include <cstring>

using namespace ocudu;

kpm_l2_counters ocudu::operator-(const kpm_l2_counters& now, const kpm_l2_counters& before)
{
  kpm_l2_counters d;
  d.dl_sdus         = now.dl_sdus - before.dl_sdus;
  d.dl_sdu_bytes    = now.dl_sdu_bytes - before.dl_sdu_bytes;
  d.dl_dropped_sdus = now.dl_dropped_sdus - before.dl_dropped_sdus;
  d.dl_delay_count  = now.dl_delay_count - before.dl_delay_count;
  d.dl_delay_sum_ns = now.dl_delay_sum_ns - before.dl_delay_sum_ns;
  for (unsigned i = 0; i != d.dl_delay_hist.size(); ++i) {
    d.dl_delay_hist[i] = now.dl_delay_hist[i] - before.dl_delay_hist[i];
  }
  d.ul_pdus      = now.ul_pdus - before.ul_pdus;
  d.ul_sdus      = now.ul_sdus - before.ul_sdus;
  d.ul_sdu_bytes = now.ul_sdu_bytes - before.ul_sdu_bytes;
  d.ul_lost_pdus = now.ul_lost_pdus - before.ul_lost_pdus;
  return d;
}

kpm_l2_counters& ocudu::operator+=(kpm_l2_counters& lhs, const kpm_l2_counters& rhs)
{
  lhs.dl_sdus += rhs.dl_sdus;
  lhs.dl_sdu_bytes += rhs.dl_sdu_bytes;
  lhs.dl_dropped_sdus += rhs.dl_dropped_sdus;
  lhs.dl_delay_count += rhs.dl_delay_count;
  lhs.dl_delay_sum_ns += rhs.dl_delay_sum_ns;
  for (unsigned i = 0; i != lhs.dl_delay_hist.size(); ++i) {
    lhs.dl_delay_hist[i] += rhs.dl_delay_hist[i];
  }
  lhs.ul_pdus += rhs.ul_pdus;
  lhs.ul_sdus += rhs.ul_sdus;
  lhs.ul_sdu_bytes += rhs.ul_sdu_bytes;
  lhs.ul_lost_pdus += rhs.ul_lost_pdus;
  return lhs;
}

e2sm_kpm_l2_aggregator::e2sm_kpm_l2_aggregator(std::shared_ptr<seams::seam_drain_worker> worker_) :
  worker(std::move(worker_))
{
  if (worker != nullptr) {
    // The bearers change at signalling rate; they need not be followed every poll period of the worker.
    identity_tap.tolerated_delay = bearer_identity_tolerated_delay;
    const seams::seam_id ids[]   = {seams::seam_id::bearer_identity};
    worker->add_tap(identity_tap, ids);
  }
}

e2sm_kpm_l2_aggregator::~e2sm_kpm_l2_aggregator()
{
  if (worker == nullptr) {
    return;
  }
  if (nof_users != 0) {
    worker->remove_tap(pdcp_tap);
  }
  worker->remove_tap(identity_tap);
}

bool e2sm_kpm_l2_aggregator::acquire() noexcept
{
  if (worker == nullptr) {
    return false;
  }
  if (nof_users == 0) {
    const seams::seam_id ids[] = {seams::seam_id::pdcp_dl, seams::seam_id::pdcp_ul};
    if (not worker->add_tap(pdcp_tap, ids)) {
      return false;
    }
  }
  ++nof_users;
  return true;
}

void e2sm_kpm_l2_aggregator::release() noexcept
{
  if (nof_users == 0) {
    return;
  }
  if (--nof_users == 0) {
    worker->remove_tap(pdcp_tap);
  }
}

kpm_l2_snapshot e2sm_kpm_l2_aggregator::read() const
{
  std::lock_guard<std::mutex> lock(mutex);
  return counters;
}

kpm_du_drb_classes e2sm_kpm_l2_aggregator::read_du_drbs() const
{
  std::lock_guard<std::mutex> lock(mutex);
  return du_classes;
}

void e2sm_kpm_l2_aggregator::tap::on_record(const seams::seam_record_header& header,
                                            span<const uint8_t>              payload) noexcept
{
  auto copy = [&payload](auto& record) {
    if (payload.size() != sizeof(record)) {
      return false;
    }
    std::memcpy(&record, payload.data(), sizeof(record));
    return true;
  };
  switch (static_cast<seams::seam_id>(header.seam)) {
    case seams::seam_id::bearer_identity: {
      seams::bearer_identity_record r;
      if (copy(r)) {
        parent.on_identity(r);
      }
      break;
    }
    case seams::seam_id::pdcp_dl: {
      seams::pdcp_dl_record r;
      if (copy(r)) {
        parent.on_pdcp_dl(r);
      }
      break;
    }
    case seams::seam_id::pdcp_ul: {
      seams::pdcp_ul_record r;
      if (copy(r)) {
        parent.on_pdcp_ul(r);
      }
      break;
    }
    default:
      break;
  }
}

void e2sm_kpm_l2_aggregator::on_identity(const seams::bearer_identity_record& r)
{
  std::lock_guard<std::mutex> lock(mutex);
  bearers.on_record(r);
  const kpm_drb_class drb{r.five_qi, r.sst, r.sd};
  if (r.source == seams::bearer_identity_record::source_cu_up) {
    if (r.event != seams::bearer_identity_record::event_removal) {
      cu_up_classes[(uint64_t{r.ue_index} << 8U) | r.drb_id] = drb;
    }
    return;
  }
  const uint32_t key = kpm_du_drb_key(static_cast<uint16_t>(r.ue_index), r.drb_id);
  if (r.event == seams::bearer_identity_record::event_removal) {
    du_classes.erase(key);
  } else {
    du_classes[key] = drb;
  }
}

e2sm_kpm_l2_aggregator::drb_targets e2sm_kpm_l2_aggregator::targets_of(uint32_t cu_up_ue_index, uint8_t rb_id)
{
  drb_targets result;
  const auto  bearer = bearers.find(cu_up_ue_index, rb_id);
  if (bearer.has_value()) {
    result.ue = &counters.ues[bearer->du_ue_index];
  } else {
    ++counters.nof_unattributed;
  }
  const auto cls = cu_up_classes.find((uint64_t{cu_up_ue_index} << 8U) | rb_id);
  if (cls == cu_up_classes.end()) {
    ++counters.nof_unclassified;
    return result;
  }
  result.cls = &counters.classes[cls->second];
  if (bearer.has_value()) {
    result.ue_class = &counters.ue_classes[{bearer->du_ue_index, cls->second}];
  }
  return result;
}

void e2sm_kpm_l2_aggregator::on_pdcp_dl(const seams::pdcp_dl_record& r)
{
  // The DRB measurements leave the SRBs, which the PDCP entities of the CU-CP report, out.
  if (r.rb_type != seams::l2_rb_drb) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex);
  const drb_targets           drb = targets_of(r.ue_index, r.rb_id);
  for (kpm_l2_counters* c : {&counters.node, drb.ue, drb.cls, drb.ue_class}) {
    if (c == nullptr) {
      continue;
    }
    c->dl_sdus += r.nof_sdus;
    c->dl_sdu_bytes += r.sdu_bytes;
    c->dl_dropped_sdus += r.nof_dropped_sdus;
    c->dl_delay_count += r.nof_pdus;
    c->dl_delay_sum_ns += r.delay_sum_ns;
    for (unsigned i = 0; i != seams::nof_l2_delay_buckets; ++i) {
      c->dl_delay_hist[i] += r.delay_hist[i];
    }
  }
}

void e2sm_kpm_l2_aggregator::on_pdcp_ul(const seams::pdcp_ul_record& r)
{
  if (r.rb_type != seams::l2_rb_drb) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex);
  const drb_targets           drb = targets_of(r.ue_index, r.rb_id);
  for (kpm_l2_counters* c : {&counters.node, drb.ue, drb.cls, drb.ue_class}) {
    if (c == nullptr) {
      continue;
    }
    c->ul_pdus += r.nof_pdus;
    c->ul_sdus += r.nof_sdus;
    c->ul_sdu_bytes += r.sdu_bytes;
    c->ul_lost_pdus += r.nof_lost_pdus;
  }
}
