// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "rlc_seams.h"
#include "ocudu/support/rtsan.h"

using namespace ocudu;

namespace {

/// Returns the identifier of the bearer as reported by the RLC records.
uint8_t seam_rb_id(rb_id_t rb_id)
{
  return rb_id.is_srb() ? srb_id_to_uint(rb_id.get_srb_id()) : static_cast<uint8_t>(rb_id.get_drb_id());
}

uint8_t seam_rb_type(rb_id_t rb_id)
{
  return rb_id.is_srb() ? seams::l2_rb_srb : seams::l2_rb_drb;
}

} // namespace

rlc_tx_seams::rlc_tx_seams(du_ue_index_t ue_index,
                           rb_id_t       rb_id,
                           timer_factory upper_timers,
                           timer_factory lower_timers) :
  upper_timer(upper_timers.create_timer()), lower_timer(lower_timers.create_timer())
{
  event_identity.du_ue_index = static_cast<uint16_t>(ue_index);
  event_identity.rb_id       = seam_rb_id(rb_id);
  event_identity.rb_type     = seam_rb_type(rb_id);
  event_identity.direction   = seams::rlc_event_record::direction_dl;
  set_mode(seams::l2_mode_tm);
  upper_timer.set(std::chrono::milliseconds(seams::l2_summary_window_ms), [this]() { upper.close(); });
  lower_timer.set(std::chrono::milliseconds(seams::l2_summary_window_ms),
                  [this]() noexcept OCUDU_RTSAN_NONBLOCKING { lower.close(); });
}

void rlc_tx_seams::set_mode(uint8_t mode)
{
  event_identity.mode           = mode;
  seams::rlc_dl_record identity = {};
  identity.du_ue_index          = event_identity.du_ue_index;
  identity.rb_id                = event_identity.rb_id;
  identity.rb_type              = event_identity.rb_type;
  identity.mode                 = mode;
  identity.part                 = seams::rlc_dl_record::part_upper;
  upper.set_identity(identity);
  identity.part = seams::rlc_dl_record::part_lower;
  lower.set_identity(identity);
}

seams::rlc_dl_record* rlc_tx_seams::add(seams::summary_window<seams::rlc_dl_record>& window, unique_timer& timer)
{
  if (not seams::armed(seams::seam_id::rlc_dl)) {
    return nullptr;
  }
  bool                  opened = false;
  seams::rlc_dl_record& r      = window.add(opened);
  if (opened) {
    timer.run();
  }
  return &r;
}

void rlc_tx_seams::event(uint8_t event, uint32_t sn, uint32_t bytes, uint32_t delay_us, uint32_t value, uint8_t flags)
{
  if (not seams::armed(seams::seam_id::rlc_event)) {
    return;
  }
  seams::rlc_event_record r = event_identity;
  r.event                   = event;
  r.flags                   = flags;
  r.sn                      = sn;
  r.bytes                   = bytes;
  r.delay_us                = delay_us;
  r.value                   = value;
  seams::emit(r);
}

void rlc_tx_seams::sdu(uint32_t pdcp_sn, uint32_t bytes)
{
  if (seams::rlc_dl_record* r = add(upper, upper_timer)) {
    ++r->nof_sdus;
    r->sdu_bytes += bytes;
  }
  event(seams::rlc_event_record::event_sdu, pdcp_sn, bytes, 0, 0);
}

void rlc_tx_seams::sdu_dropped(uint32_t pdcp_sn, uint32_t bytes)
{
  if (seams::rlc_dl_record* r = add(upper, upper_timer)) {
    ++r->nof_sdus;
    ++r->nof_dropped_sdus;
    r->sdu_bytes += bytes;
  }
  event(seams::rlc_event_record::event_sdu_dropped, pdcp_sn, bytes, 0, 0);
}

void rlc_tx_seams::discard(uint32_t pdcp_sn_start, uint32_t nof_discarded, uint32_t nof_failures)
{
  if (seams::rlc_dl_record* r = add(upper, upper_timer)) {
    r->nof_discarded_sdus += nof_discarded;
    r->nof_discard_failures += nof_failures;
  }
  event(seams::rlc_event_record::event_discard, pdcp_sn_start, 0, 0, nof_discarded);
}

void rlc_tx_seams::stop_upper()
{
  upper_timer.stop();
  upper.close({}, seams::rlc_dl_record::flag_stopped);
}

void rlc_tx_seams::stop_lower()
{
  lower_timer.stop();
  lower.close({}, seams::rlc_dl_record::flag_stopped);
}

void rlc_tx_seams::pdu(uint32_t sn, uint32_t bytes, bool is_retx, uint8_t segment_flags, uint32_t retx_count)
{
  if (seams::rlc_dl_record* r = add(lower, lower_timer)) {
    if (is_retx) {
      ++r->nof_retx_pdus;
      r->retx_bytes += bytes;
    } else {
      ++r->nof_pdus;
    }
    r->pdu_bytes += bytes;
  }
  event(is_retx ? seams::rlc_event_record::event_pdu_retx : seams::rlc_event_record::event_pdu_tx,
        sn,
        bytes,
        0,
        retx_count,
        segment_flags);
}

void rlc_tx_seams::sdu_sent(uint32_t sn, uint32_t bytes, uint64_t delay_ns)
{
  if (seams::rlc_dl_record* r = add(lower, lower_timer)) {
    ++r->nof_sdus_sent;
    seams::add_l2_delay(*r, delay_ns);
  }
  event(seams::rlc_event_record::event_sdu_sent, sn, bytes, seams::saturated_us(delay_ns), 0);
}

void rlc_tx_seams::status_tx(uint32_t bytes)
{
  if (seams::rlc_dl_record* r = add(lower, lower_timer)) {
    ++r->nof_status_tx;
    r->pdu_bytes += bytes;
  }
}

void rlc_tx_seams::status_rx(uint32_t ack_sn, uint32_t nof_nacks)
{
  if (seams::rlc_dl_record* r = add(lower, lower_timer)) {
    ++r->nof_status_rx;
  }
  event(seams::rlc_event_record::event_status_rx, ack_sn, 0, 0, nof_nacks);
}

void rlc_tx_seams::max_retx(uint32_t sn, uint32_t retx_count)
{
  if (seams::rlc_dl_record* r = add(lower, lower_timer)) {
    ++r->nof_max_retx;
  }
  event(seams::rlc_event_record::event_max_retx, sn, 0, 0, retx_count);
}

void rlc_tx_seams::delivered(uint32_t pdcp_sn)
{
  event(seams::rlc_event_record::event_delivered, pdcp_sn, 0, 0, 0);
}

rlc_rx_seams::rlc_rx_seams(du_ue_index_t ue_index, rb_id_t rb_id, timer_factory timers) : timer(timers.create_timer())
{
  event_identity.du_ue_index = static_cast<uint16_t>(ue_index);
  event_identity.rb_id       = seam_rb_id(rb_id);
  event_identity.rb_type     = seam_rb_type(rb_id);
  event_identity.direction   = seams::rlc_event_record::direction_ul;
  set_mode(seams::l2_mode_tm);
  timer.set(std::chrono::milliseconds(seams::l2_summary_window_ms), [this]() { window.close(); });
}

void rlc_rx_seams::set_mode(uint8_t mode)
{
  event_identity.mode           = mode;
  seams::rlc_ul_record identity = {};
  identity.du_ue_index          = event_identity.du_ue_index;
  identity.rb_id                = event_identity.rb_id;
  identity.rb_type              = event_identity.rb_type;
  identity.mode                 = mode;
  window.set_identity(identity);
}

seams::rlc_ul_record* rlc_rx_seams::add()
{
  if (not seams::armed(seams::seam_id::rlc_ul)) {
    return nullptr;
  }
  bool                  opened = false;
  seams::rlc_ul_record& r      = window.add(opened);
  if (opened) {
    timer.run();
  }
  return &r;
}

void rlc_rx_seams::event(uint8_t event, uint32_t sn, uint32_t bytes, uint32_t delay_us, uint32_t value)
{
  if (not seams::armed(seams::seam_id::rlc_event)) {
    return;
  }
  seams::rlc_event_record r = event_identity;
  r.event                   = event;
  r.sn                      = sn;
  r.bytes                   = bytes;
  r.delay_us                = delay_us;
  r.value                   = value;
  seams::emit(r);
}

void rlc_rx_seams::pdu(uint32_t sn, uint32_t bytes)
{
  if (seams::rlc_ul_record* r = add()) {
    ++r->nof_pdus;
    r->pdu_bytes += bytes;
  }
  event(seams::rlc_event_record::event_pdu_rx, sn, bytes, 0, 0);
}

void rlc_rx_seams::control_pdu(uint32_t bytes)
{
  if (seams::rlc_ul_record* r = add()) {
    ++r->nof_control_pdus;
    r->pdu_bytes += bytes;
  }
}

void rlc_rx_seams::malformed(uint32_t bytes)
{
  if (seams::rlc_ul_record* r = add()) {
    ++r->nof_malformed_pdus;
  }
  event(seams::rlc_event_record::event_malformed, 0, bytes, 0, 0);
}

void rlc_rx_seams::lost(uint32_t sn)
{
  if (seams::rlc_ul_record* r = add()) {
    ++r->nof_lost_pdus;
  }
  event(seams::rlc_event_record::event_pdu_lost, sn, 0, 0, 0);
}

void rlc_rx_seams::sdu_delivered(uint32_t sn, uint32_t bytes, uint64_t delay_ns)
{
  if (seams::rlc_ul_record* r = add()) {
    ++r->nof_sdus;
    r->sdu_bytes += bytes;
    seams::add_l2_delay(*r, delay_ns);
  }
  event(seams::rlc_event_record::event_sdu_delivered, sn, bytes, seams::saturated_us(delay_ns), 0);
}

void rlc_rx_seams::stop()
{
  timer.stop();
  window.close({}, seams::rlc_ul_record::flag_stopped);
}
