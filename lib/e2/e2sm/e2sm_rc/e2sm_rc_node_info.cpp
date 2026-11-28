// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/f1ap/f1ap.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include <algorithm>

using namespace ocudu;

bool e2sm_rc_node_info_source::update_from_f1_setup_request(const byte_buffer& pdu)
{
  asn1::f1ap::f1ap_pdu_c f1ap_pdu;
  asn1::cbit_ref         bref(pdu);
  if (asn1::unpack(f1ap_pdu, bref) != asn1::OCUDUASN_SUCCESS or
      f1ap_pdu.type().value != asn1::f1ap::f1ap_pdu_c::types_opts::init_msg or
      f1ap_pdu.init_msg().value.type().value !=
          asn1::f1ap::f1ap_elem_procs_o::init_msg_c::types_opts::f1_setup_request) {
    return false;
  }
  const auto& request = f1ap_pdu.init_msg().value.f1_setup_request();

  std::vector<e2sm_rc_cell_info> cells;
  if (request->gnb_du_served_cells_list_present) {
    for (const auto& container : request->gnb_du_served_cells_list) {
      const auto& item = container.value().gnb_du_served_cells_item();
      const auto& cgi  = item.served_cell_info.nr_cgi;

      std::array<uint8_t, 3> plmn_bytes;
      std::copy(cgi.plmn_id.begin(), cgi.plmn_id.end(), plmn_bytes.begin());
      auto plmn = plmn_identity::from_bytes(plmn_bytes);
      auto nci  = nr_cell_identity::create(cgi.nr_cell_id.to_number());
      if (not plmn.has_value() or not nci.has_value()) {
        return false;
      }

      e2sm_rc_cell_info cell;
      cell.nr_cgi = nr_cell_global_id_t{plmn.value(), nci.value()};
      byte_buffer   packed;
      asn1::bit_ref writer(packed);
      if (asn1::pack(writer, item.served_cell_info) != asn1::OCUDUASN_SUCCESS) {
        return false;
      }
      cell.served_cell_info.assign(packed.begin(), packed.end());
      if (item.gnb_du_sys_info_present) {
        cell.mib.assign(item.gnb_du_sys_info.mib_msg.begin(), item.gnb_du_sys_info.mib_msg.end());
      }
      cells.push_back(std::move(cell));
    }
  }
  update(std::move(cells));
  return true;
}

void e2sm_rc_node_info_source::update(std::vector<e2sm_rc_cell_info> cells)
{
  std::lock_guard<std::mutex> serial(update_mutex);

  e2sm_rc_node_info_change                change;
  std::vector<e2sm_rc_node_info_listener> to_call;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& cell : cells) {
      auto it = std::find_if(
          current.begin(), current.end(), [&cell](const e2sm_rc_cell_info& old) { return old.nr_cgi == cell.nr_cgi; });
      if (it == current.end() or *it != cell) {
        change.changed.push_back(cell);
      }
    }
    for (const auto& old : current) {
      if (std::none_of(cells.begin(), cells.end(), [&old](const e2sm_rc_cell_info& cell) {
            return cell.nr_cgi == old.nr_cgi;
          })) {
        change.deleted.push_back(old.nr_cgi);
      }
    }
    current = std::move(cells);
    if (change.changed.empty() and change.deleted.empty()) {
      return;
    }
    for (const auto& listener : listeners) {
      to_call.push_back(listener.second);
    }
  }
  // The listeners are called without the lock, so that they may read the cells.
  for (const auto& listener : to_call) {
    listener(change);
  }
}

std::vector<e2sm_rc_cell_info> e2sm_rc_node_info_source::cells() const
{
  std::lock_guard<std::mutex> lock(mutex);
  return current;
}

uint64_t e2sm_rc_node_info_source::add_listener(e2sm_rc_node_info_listener listener)
{
  std::lock_guard<std::mutex> lock(mutex);
  const uint64_t              id = next_listener_id++;
  listeners.emplace(id, std::move(listener));
  return id;
}

void e2sm_rc_node_info_source::remove_listener(uint64_t id)
{
  // An update in progress may still hold a copy of the listener: taking the update lock waits for it.
  std::lock_guard<std::mutex> serial(update_mutex);
  std::lock_guard<std::mutex> lock(mutex);
  listeners.erase(id);
}
