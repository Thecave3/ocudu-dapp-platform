// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_bulk.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include <memory>
#include <mutex>

namespace ocudu {

/// \brief Link of the agent of one Near-RT RIC to the bulk plane of the node.
///
/// It holds the session of the TNL association of the RIC and makes the delivery of each action that asked for
/// delivery by reference. Safe from any thread but a radio one.
class e2_bulk_link
{
public:
  /// \param plane Bulk plane of the node, or nullptr when the node has none: every report then travels in band.
  e2_bulk_link(std::shared_ptr<e2_bulk_plane> plane, unsigned ric_index);
  ~e2_bulk_link();

  /// \brief Opens the session of a new TNL association of the RIC.
  /// \param authorised   Whether the role of the RIC grants delivery by reference.
  /// \param required_uid User that the process of the RIC must run as on the data channel.
  void open(bool authorised, std::optional<uint32_t> required_uid);

  /// Ends the session of the association: its token, connection and regions.
  void close();

  /// Makes the delivery of an action on a RAN function, with the minimum of its request.
  std::unique_ptr<e2sm_bulk_delivery> make_delivery(uint16_t ran_function_id, uint32_t minimum_bytes);

  /// Wraps the header of a report that its service model sends in band, for an action that asked for delivery by
  /// reference.
  static std::vector<uint8_t> wrap_in_band(span<const uint8_t> header, e2_bulk_in_band_reason reason);

  /// State of the link that the deliveries share and that outlives it.
  struct shared_state {
    std::shared_ptr<e2_bulk_plane>   plane;
    std::mutex                       mutex;
    std::shared_ptr<e2_bulk_session> session;
    bool                             authorised = false;
    unsigned                         ric_index  = 0;
  };

private:
  std::shared_ptr<shared_state> state;
};

} // namespace ocudu
