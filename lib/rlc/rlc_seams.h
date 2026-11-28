// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/instrumentation/seams/seam_summary.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/rb_id.h"
#include "ocudu/support/timers.h"

namespace ocudu {

/// \brief Seams \c rlc.dl and \c rlc.event of a transmitting RLC entity.
///
/// The upper side runs on the UE executor and the lower side on the cell executor, each with its own window and timer.
/// The entity calls the methods behind \c OCUDU_SEAM2(rlc_dl, rlc_event, ...) only.
class rlc_tx_seams
{
public:
  rlc_tx_seams(du_ue_index_t ue_index, rb_id_t rb_id, timer_factory upper_timers, timer_factory lower_timers);

  /// Sets the RLC mode reported by the records.
  void set_mode(uint8_t mode);

  // Upper side.
  void sdu(uint32_t pdcp_sn, uint32_t bytes);
  void sdu_dropped(uint32_t pdcp_sn, uint32_t bytes);
  void discard(uint32_t pdcp_sn_start, uint32_t nof_discarded, uint32_t nof_failures);
  /// Stops the timer of the upper side and emits its last record.
  void stop_upper();

  // Lower side.
  void pdu(uint32_t sn, uint32_t bytes, bool is_retx, uint8_t segment_flags, uint32_t retx_count);
  void sdu_sent(uint32_t sn, uint32_t bytes, uint64_t delay_ns);
  void status_tx(uint32_t bytes);
  void status_rx(uint32_t ack_sn, uint32_t nof_nacks);
  void max_retx(uint32_t sn, uint32_t retx_count);
  void delivered(uint32_t pdcp_sn);
  /// Stops the timer of the lower side and emits its last record.
  void stop_lower();

private:
  seams::rlc_dl_record* add(seams::summary_window<seams::rlc_dl_record>& window, unique_timer& timer);
  void event(uint8_t event, uint32_t sn, uint32_t bytes, uint32_t delay_us, uint32_t value, uint8_t flags = 0);

  seams::rlc_event_record                     event_identity = {};
  seams::summary_window<seams::rlc_dl_record> upper;
  seams::summary_window<seams::rlc_dl_record> lower;
  unique_timer                                upper_timer;
  unique_timer                                lower_timer;
};

/// \brief Seams \c rlc.ul and \c rlc.event of a receiving RLC entity, which runs on the UE executor.
class rlc_rx_seams
{
public:
  rlc_rx_seams(du_ue_index_t ue_index, rb_id_t rb_id, timer_factory timers);

  /// Sets the RLC mode reported by the records.
  void set_mode(uint8_t mode);

  void pdu(uint32_t sn, uint32_t bytes);
  void control_pdu(uint32_t bytes);
  void malformed(uint32_t bytes);
  void lost(uint32_t sn);
  void sdu_delivered(uint32_t sn, uint32_t bytes, uint64_t delay_ns);
  /// Stops the timer and emits the last record.
  void stop();

private:
  seams::rlc_ul_record* add();
  void                  event(uint8_t event, uint32_t sn, uint32_t bytes, uint32_t delay_us, uint32_t value);

  seams::rlc_event_record                     event_identity = {};
  seams::summary_window<seams::rlc_ul_record> window;
  unique_timer                                timer;
};

} // namespace ocudu
