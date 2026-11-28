// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_association_set.h"
#include "ocudu/e2/gateways/e2_connection_client.h"
#include <algorithm>
#include <arpa/inet.h>

using namespace ocudu;
using namespace asn1::e2ap;

e2_procedure_class ocudu::classify_e2ap_pdu(const e2ap_pdu_c& pdu)
{
  uint16_t code = 0;
  switch (pdu.type().value) {
    case e2ap_pdu_c::types_opts::init_msg:
      code = pdu.init_msg().proc_code;
      break;
    case e2ap_pdu_c::types_opts::successful_outcome:
      code = pdu.successful_outcome().proc_code;
      break;
    case e2ap_pdu_c::types_opts::unsuccessful_outcome:
      code = pdu.unsuccessful_outcome().proc_code;
      break;
    default:
      break;
  }
  switch (code) {
    case ASN1_E2AP_ID_RIC_CTRL:
    case ASN1_E2AP_ID_RIC_IND:
    case ASN1_E2AP_ID_RIC_SUB:
    case ASN1_E2AP_ID_RIC_SUB_DELETE:
    case ASN1_E2AP_ID_RIC_SUB_DELETE_REQUIRED:
    case ASN1_E2AP_ID_RIC_SUB_MOD:
    case ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED:
    case ASN1_E2AP_ID_RIC_QUERY:
    case ASN1_E2AP_ID_RIC_SUB_AUDIT:
      return e2_procedure_class::ric_service;
    default:
      return e2_procedure_class::support_function;
  }
}

std::optional<std::string> ocudu::tnl_address_to_string(const tnl_info_s& tnl)
{
  const size_t nof_bits   = tnl.tnl_address.length();
  const size_t nof_octets = tnl.tnl_address.nof_octets();
  // The bit string holds its octets in the reverse of the network order.
  const auto network_octet          = [&](size_t index) { return tnl.tnl_address.data()[nof_octets - 1 - index]; };
  char       text[INET6_ADDRSTRLEN] = {};
  if (nof_bits == 32 or nof_bits == 160) {
    // An IPv4 address, alone or ahead of an IPv6 address.
    uint8_t octets[4];
    for (unsigned i = 0; i != 4; ++i) {
      octets[i] = network_octet(i);
    }
    if (::inet_ntop(AF_INET, octets, text, sizeof(text)) != nullptr) {
      return std::string(text);
    }
    return std::nullopt;
  }
  if (nof_bits == 128) {
    uint8_t octets[16];
    for (unsigned i = 0; i != 16; ++i) {
      octets[i] = network_octet(i);
    }
    if (::inet_ntop(AF_INET6, octets, text, sizeof(text)) != nullptr) {
      return std::string(text);
    }
  }
  return std::nullopt;
}

std::optional<tnl_info_s> ocudu::tnl_info_from_address(const std::string& address)
{
  uint8_t    octets[16];
  tnl_info_s out;
  size_t     nof_octets = 0;
  if (::inet_pton(AF_INET, address.c_str(), octets) == 1) {
    nof_octets = 4;
  } else if (::inet_pton(AF_INET6, address.c_str(), octets) == 1) {
    nof_octets = 16;
  } else {
    return std::nullopt;
  }
  out.tnl_address.resize(nof_octets * 8);
  // The bit string holds its octets in the reverse of the network order.
  std::reverse_copy(octets, octets + nof_octets, out.tnl_address.data());
  return out;
}

static std::optional<uint16_t> tnl_port(const tnl_info_s& tnl)
{
  if (not tnl.tnl_port_present) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(tnl.tnl_port.to_number());
}

static bool covers_class(tnl_usage_e usage, e2_procedure_class cls)
{
  return usage == tnl_usage_e::both or (cls == e2_procedure_class::ric_service and usage == tnl_usage_e::ric_service) or
         (cls == e2_procedure_class::support_function and usage == tnl_usage_e::support_function);
}

namespace {

/// Receiver of the PDUs of an association beyond the first. Its destruction is the loss of the association.
class additional_rx_channel final : public e2_message_notifier
{
public:
  additional_rx_channel(e2_message_handler& handler_, std::function<void()> on_loss_) :
    handler(handler_), on_loss(std::move(on_loss_))
  {
  }
  ~additional_rx_channel() override { on_loss(); }

  void on_new_message(const e2_message& msg) override { handler.handle_message(msg); }
  void on_undecodable_message() override { handler.handle_undecodable_message(); }

private:
  e2_message_handler&   handler;
  std::function<void()> on_loss;
};

} // namespace

e2_association_set::e2_association_set(e2_connection_client&   client_,
                                       e2_message_handler&     rx_handler_,
                                       task_executor&          exec_,
                                       ocudulog::basic_logger& logger_) :
  client(client_), rx_handler(rx_handler_), exec(exec_), logger(logger_)
{
}

e2_association_set::~e2_association_set()
{
  alive->store(false);
  clear();
}

void e2_association_set::set_primary(e2_message_notifier* primary_)
{
  primary     = primary_;
  primary_use = tnl_usage_e::both;
}

void e2_association_set::send(const e2_message& msg)
{
  const e2_procedure_class cls = classify_e2ap_pdu(msg.pdu);
  // The association of that usage alone first, then one of both usages.
  for (const bool exact : {true, false}) {
    for (association& item : additional) {
      if (exact ? (item.usage != tnl_usage_e::both and covers_class(item.usage, cls))
                : item.usage == tnl_usage_e::both) {
        item.tx->on_new_message(msg);
        return;
      }
    }
    if (primary != nullptr and (exact ? (primary_use != tnl_usage_e::both and covers_class(primary_use, cls))
                                      : primary_use == tnl_usage_e::both)) {
      primary->on_new_message(msg);
      return;
    }
  }
  // No association covers the class: the first one carries it, as it did before any Connection Update.
  if (primary != nullptr) {
    primary->on_new_message(msg);
  }
}

e2_association_set::association* e2_association_set::find(const tnl_info_s& tnl)
{
  std::optional<std::string> address = tnl_address_to_string(tnl);
  if (not address.has_value()) {
    return nullptr;
  }
  const std::optional<uint16_t> port = tnl_port(tnl);
  auto                          it   = std::find_if(additional.begin(), additional.end(), [&](const association& item) {
    return item.address == *address and (not port.has_value() or not item.port.has_value() or *port == *item.port);
  });
  return it != additional.end() ? &*it : nullptr;
}

bool e2_association_set::covers(tnl_usage_e primary_usage, const std::vector<tnl_usage_e>& others) const
{
  for (const e2_procedure_class cls : {e2_procedure_class::ric_service, e2_procedure_class::support_function}) {
    bool covered = covers_class(primary_usage, cls);
    for (const tnl_usage_e usage : others) {
      covered = covered or covers_class(usage, cls);
    }
    if (not covered) {
      return false;
    }
  }
  return true;
}

void e2_association_set::restore_coverage()
{
  std::vector<tnl_usage_e> usages;
  for (const association& item : additional) {
    usages.push_back(item.usage);
  }
  if (not covers(primary_use, usages)) {
    logger.info("E2: the first association to the Near-RT RIC carries every procedure again");
    primary_use = tnl_usage_e::both;
  }
}

bool e2_association_set::add(const tnl_info_s& tnl, tnl_usage_e usage)
{
  std::optional<std::string> address = tnl_address_to_string(tnl);
  if (not address.has_value()) {
    logger.warning("E2 Connection Update: an association to add has a TNL address that is neither IPv4 nor IPv6");
    return false;
  }
  if (find(tnl) != nullptr) {
    logger.warning("E2 Connection Update: the node already has an association to {}", *address);
    return false;
  }
  const uint64_t id          = next_id++;
  auto           notice_loss = [this, id, set_alive = alive]() {
    if (not set_alive->load()) {
      return;
    }
    // The gateway reports the loss from its own thread.
    if (not exec.defer([this, id, set_alive]() {
          if (set_alive->load()) {
            on_lost(id);
          }
        })) {
      logger.warning("E2: failed to dispatch the loss of an additional association");
    }
  };
  std::unique_ptr<e2_message_notifier> tx = client.handle_e2_additional_connection_request(
      std::make_unique<additional_rx_channel>(rx_handler, std::move(notice_loss)), *address, tnl_port(tnl));
  if (tx == nullptr) {
    logger.warning("E2 Connection Update: the node cannot set up an association to {}", *address);
    return false;
  }
  logger.info("E2 Connection Update: association {} to {} set up, usage {}", id, *address, usage.to_string());
  additional.push_back(association{*address, tnl_port(tnl), usage, std::move(tx), id, tnl});
  return true;
}

bool e2_association_set::modify(const tnl_info_s& tnl, tnl_usage_e usage)
{
  association*             target = find(tnl);
  std::vector<tnl_usage_e> others;
  for (const association& item : additional) {
    others.push_back(&item == target ? usage : item.usage);
  }
  if (not covers(target == nullptr ? usage : primary_use, others)) {
    logger.warning("E2 Connection Update: the usage {} would leave a class of procedures without an association",
                   usage.to_string());
    return false;
  }
  if (target == nullptr) {
    primary_use = usage;
  } else {
    target->usage = usage;
  }
  return true;
}

bool e2_association_set::remove(const tnl_info_s& tnl)
{
  auto it =
      std::find_if(additional.begin(), additional.end(), [&](const association& item) { return &item == find(tnl); });
  if (it == additional.end()) {
    return false;
  }
  logger.info("E2 Connection Update: association {} to {} removed", it->id, it->address);
  // Destroying the sender takes the association down; its loss then finds no entry.
  additional.erase(it);
  restore_coverage();
  return true;
}

void e2_association_set::clear()
{
  additional.clear();
  primary_use = tnl_usage_e::both;
}

void e2_association_set::on_lost(uint64_t id)
{
  auto it = std::find_if(additional.begin(), additional.end(), [id](const association& item) { return item.id == id; });
  if (it == additional.end()) {
    return;
  }
  logger.warning("E2: additional association {} to {} lost", it->id, it->address);
  const tnl_info_s ric_endpoint = it->tnl;
  additional.erase(it);
  restore_coverage();
  if (on_loss) {
    on_loss(ric_endpoint);
  }
}
