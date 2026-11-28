// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief TNL associations of an E2 agent to its Near-RT RIC, as E2 Connection Update sets them up (O-RAN.WG3.TS.E2AP,
/// Section 8.3.6).

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2.h"
#include "ocudu/support/executors/task_executor.h"
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

class e2_connection_client;

/// Class of the E2AP procedures that an association carries, as per O-RAN.WG3.TS.E2AP, Section 9.2.36.
enum class e2_procedure_class { ric_service, support_function };

/// Returns the class of the procedure of a PDU: the procedures of the RIC services (subscription, indication,
/// control, query, audit) or the global procedures that support them.
e2_procedure_class classify_e2ap_pdu(const asn1::e2ap::e2ap_pdu_c& pdu);

/// Returns the transport address of a TNL information IE in text form, or nullopt when it is neither IPv4 nor IPv6.
std::optional<std::string> tnl_address_to_string(const asn1::e2ap::tnl_info_s& tnl);

/// Returns the TNL information of an IPv4 or IPv6 address in text form, without a port, or nullopt.
std::optional<asn1::e2ap::tnl_info_s> tnl_info_from_address(const std::string& address);

/// \brief Associations of an agent to its RIC beyond the first, and the usage of each.
///
/// The first association is the one that the agent sets up and over which it runs E2 Setup. E2 Connection Update adds,
/// modifies and removes the others. A PDU that the node sends goes over an association whose usage covers its class,
/// the most specific first. Every method runs on the E2 executor.
class e2_association_set
{
public:
  e2_association_set(e2_connection_client&   client_,
                     e2_message_handler&     rx_handler_,
                     task_executor&          exec_,
                     ocudulog::basic_logger& logger_);
  ~e2_association_set();

  /// Sets the first association, or nullptr when it is down. Its usage starts as \c both.
  void set_primary(e2_message_notifier* primary_);

  /// Sends a PDU over the association whose usage covers its class.
  void send(const e2_message& msg);

  /// \brief Sets up an association to the RIC endpoint of the TNL information, with the given usage.
  /// \return False if the node cannot reach the endpoint, or already has an association to it.
  bool add(const asn1::e2ap::tnl_info_s& tnl, asn1::e2ap::tnl_usage_e usage);

  /// \brief Changes the usage of the association to the RIC endpoint of the TNL information, the first one if no other
  /// names that endpoint.
  /// \return False if the change would leave a class of procedures without an association.
  bool modify(const asn1::e2ap::tnl_info_s& tnl, asn1::e2ap::tnl_usage_e usage);

  /// \brief Removes the association to the RIC endpoint of the TNL information.
  /// \return False if the TNL information names the first association, which E2 Connection Update does not remove.
  bool remove(const asn1::e2ap::tnl_info_s& tnl);

  /// Returns true if the TNL information names an association beyond the first.
  bool has(const asn1::e2ap::tnl_info_s& tnl) { return find(tnl) != nullptr; }

  /// Removes every association beyond the first.
  void clear();

  /// Receiver of the loss of an association beyond the first: the TNL information of its RIC endpoint.
  using loss_handler = std::function<void(const asn1::e2ap::tnl_info_s& ric_endpoint)>;

  /// Sets the receiver of the losses of the associations beyond the first.
  void set_loss_handler(loss_handler handler) { on_loss = std::move(handler); }

  /// Returns the number of associations beyond the first.
  size_t nof_additional() const { return additional.size(); }

  /// Returns the usage of the first association.
  asn1::e2ap::tnl_usage_e primary_usage() const { return primary_use; }

private:
  struct association {
    std::string                          address;
    std::optional<uint16_t>              port;
    asn1::e2ap::tnl_usage_e              usage;
    std::unique_ptr<e2_message_notifier> tx;
    uint64_t                             id = 0;
    /// TNL information of the RIC endpoint, as E2 Connection Update named it.
    asn1::e2ap::tnl_info_s tnl;
  };

  /// Returns the association to the endpoint of the TNL information beyond the first, or nullptr.
  association* find(const asn1::e2ap::tnl_info_s& tnl);
  /// Returns true if the usages of the first association and of the given ones cover both classes.
  bool covers(asn1::e2ap::tnl_usage_e primary, const std::vector<asn1::e2ap::tnl_usage_e>& others) const;
  /// Gives the first association both usages again if the others no longer cover a class.
  void restore_coverage();
  /// Handles the loss of an association beyond the first.
  void on_lost(uint64_t id);

  e2_connection_client&              client;
  e2_message_handler&                rx_handler;
  task_executor&                     exec;
  ocudulog::basic_logger&            logger;
  e2_message_notifier*               primary     = nullptr;
  asn1::e2ap::tnl_usage_e            primary_use = asn1::e2ap::tnl_usage_e::both;
  std::vector<association>           additional;
  uint64_t                           next_id = 1;
  std::shared_ptr<std::atomic<bool>> alive   = std::make_shared<std::atomic<bool>>(true);
  loss_handler                       on_loss;
};

} // namespace ocudu
