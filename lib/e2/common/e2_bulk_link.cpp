// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_bulk_link.h"

using namespace ocudu;

namespace {

/// Delivery of the reports of one action that asked for delivery by reference.
class bulk_delivery_impl final : public e2sm_bulk_delivery
{
public:
  bulk_delivery_impl(std::shared_ptr<e2_bulk_link::shared_state> link_,
                     uint16_t                                    ran_function_id_,
                     uint32_t                                    minimum_bytes_) :
    link(std::move(link_)), ran_function_id(ran_function_id_), minimum_bytes(minimum_bytes_)
  {
  }

  size_t maximum_report_bytes() const noexcept override
  {
    std::lock_guard<std::mutex> lock(link->mutex);
    if (link->plane == nullptr or not link->authorised) {
      return e2sm_maximum_report_bytes;
    }
    return std::max(link->plane->maximum_row_bytes(), e2sm_maximum_report_bytes);
  }

  e2sm_bulk_outcome deliver(span<const uint8_t> header, span<const uint8_t> message) noexcept override
  {
    e2sm_bulk_outcome out;
    try {
      std::shared_ptr<e2_bulk_session> session;
      bool                             has_plane  = false;
      bool                             authorised = false;
      {
        std::lock_guard<std::mutex> lock(link->mutex);
        session    = link->session;
        has_plane  = link->plane != nullptr;
        authorised = link->authorised;
      }
      e2_bulk_in_band in_band;
      if (not has_plane) {
        in_band.reason = e2_bulk_in_band_reason::no_data_channel;
      } else if (not authorised) {
        in_band.reason = e2_bulk_in_band_reason::not_authorised;
      } else if (session == nullptr) {
        in_band.reason = e2_bulk_in_band_reason::no_data_channel;
      } else if (not session->connected()) {
        // The header tells the RIC how to connect; the report is not withheld meanwhile.
        in_band.reason       = e2_bulk_in_band_reason::channel_not_connected;
        in_band.data_channel = session->offer();
      } else if (message.size() < minimum_bytes) {
        in_band.reason = e2_bulk_in_band_reason::below_minimum;
      } else {
        if (writer == nullptr or writer_session != session) {
          // The region of the function for this RIC, shared with its other actions on the function.
          writer         = session->writer(ran_function_id);
          writer_session = session;
        }
        std::optional<e2_bulk_reference> reference =
            writer != nullptr ? writer->write(message) : std::optional<e2_bulk_reference>{};
        if (reference.has_value()) {
          e2_bulk_indication_header wrapped;
          wrapped.delivery = std::move(*reference);
          wrapped.indication_header.assign(header.begin(), header.end());
          out.header       = encode_e2_bulk_indication_header(wrapped);
          out.by_reference = not out.header.empty();
          return out;
        }
        in_band.reason = e2_bulk_in_band_reason::row_unavailable;
      }
      e2_bulk_indication_header wrapped;
      wrapped.delivery = std::move(in_band);
      wrapped.indication_header.assign(header.begin(), header.end());
      out.header = encode_e2_bulk_indication_header(wrapped);
    } catch (...) {
      out = {};
    }
    return out;
  }

private:
  std::shared_ptr<e2_bulk_link::shared_state> link;
  const uint16_t                              ran_function_id;
  const uint32_t                              minimum_bytes;
  /// Writer of the region of the function, of the session in which it was obtained. Touched by the thread that makes
  /// the reports of the action.
  std::shared_ptr<e2_bulk_writer>  writer;
  std::shared_ptr<e2_bulk_session> writer_session;
};

} // namespace

e2_bulk_link::e2_bulk_link(std::shared_ptr<e2_bulk_plane> plane, unsigned ric_index) :
  state(std::make_shared<shared_state>())
{
  state->plane     = std::move(plane);
  state->ric_index = ric_index;
}

e2_bulk_link::~e2_bulk_link()
{
  close();
}

void e2_bulk_link::open(bool authorised, std::optional<uint32_t> required_uid)
{
  std::unique_ptr<e2_bulk_session> session;
  if (state->plane != nullptr and authorised) {
    session = state->plane->open_session(state->ric_index, required_uid);
  }
  std::shared_ptr<e2_bulk_session> previous;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    previous          = std::move(state->session);
    state->session    = std::move(session);
    state->authorised = authorised;
  }
}

void e2_bulk_link::close()
{
  std::shared_ptr<e2_bulk_session> previous;
  std::lock_guard<std::mutex>      lock(state->mutex);
  previous = std::move(state->session);
}

std::unique_ptr<e2sm_bulk_delivery> e2_bulk_link::make_delivery(uint16_t ran_function_id, uint32_t minimum_bytes)
{
  return std::make_unique<bulk_delivery_impl>(state, ran_function_id, minimum_bytes);
}

std::vector<uint8_t> e2_bulk_link::wrap_in_band(span<const uint8_t> header, e2_bulk_in_band_reason reason)
{
  e2_bulk_indication_header wrapped;
  wrapped.delivery = e2_bulk_in_band{reason, std::nullopt};
  wrapped.indication_header.assign(header.begin(), header.end());
  return encode_e2_bulk_indication_header(wrapped);
}
