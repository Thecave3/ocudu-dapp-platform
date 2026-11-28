// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Information of the served cells of a DU that E2SM-RC REPORT style 3, E2 Node Information, reports.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/ran/nr_cgi.h"
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace ocudu {

/// Information of one served cell of a DU.
struct e2sm_rc_cell_info {
  nr_cell_global_id_t nr_cgi;
  /// Served Cell Information of the cell (TS 38.473, clause 9.3.1.10), APER encoded, as the DU sent it to the CU-CP.
  std::vector<uint8_t> served_cell_info;
  /// MIB of the cell (TS 38.331), as the gNB-DU System Information of the cell carries it. Empty if the DU sent none.
  std::vector<uint8_t> mib;

  bool operator==(const e2sm_rc_cell_info& other) const
  {
    return nr_cgi == other.nr_cgi and served_cell_info == other.served_cell_info and mib == other.mib;
  }
  bool operator!=(const e2sm_rc_cell_info& other) const { return not(*this == other); }
};

/// Change of the served cells of a DU.
struct e2sm_rc_node_info_change {
  /// Cells that were added or whose information changed, with their new information.
  std::vector<e2sm_rc_cell_info> changed;
  /// Cells that the DU no longer serves.
  std::vector<nr_cell_global_id_t> deleted;
};

/// \brief Receiver of the changes of the served cells.
///
/// The source calls it from the thread that updated the cells, without holding a lock of its own. It does not call the
/// source back.
using e2sm_rc_node_info_listener = std::function<void(const e2sm_rc_node_info_change&)>;

/// \brief Served cells of a DU, as its last F1 Setup stated them.
///
/// The DU updates it from the F1 SETUP REQUEST of every successful F1 Setup. Every method is safe to call from any
/// thread.
class e2sm_rc_node_info_source
{
public:
  /// \brief Replaces the served cells with those of a packed F1AP PDU that holds an F1 SETUP REQUEST.
  /// \return False if the PDU is not an F1 SETUP REQUEST that decodes. The cells are then left as they are.
  bool update_from_f1_setup_request(const byte_buffer& pdu);

  /// Replaces the served cells and reports the difference to the listeners.
  void update(std::vector<e2sm_rc_cell_info> cells);

  /// Returns the served cells. Empty until the first update.
  std::vector<e2sm_rc_cell_info> cells() const;

  /// Adds a listener of the changes and returns its identifier, never zero.
  uint64_t add_listener(e2sm_rc_node_info_listener listener);

  /// Removes a listener. The source does not call it once the method returns.
  void remove_listener(uint64_t id);

private:
  mutable std::mutex                             mutex;
  std::vector<e2sm_rc_cell_info>                 current;
  std::map<uint64_t, e2sm_rc_node_info_listener> listeners;
  uint64_t                                       next_listener_id = 1;
  /// Serialises the updates, so that listeners see the changes in the order of the updates.
  std::mutex update_mutex;
};

} // namespace ocudu
