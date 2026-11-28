// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2sm/rc_report_function_core.h"
#include "e2sm_rc_asn1_packer.h"
#include "e2sm_rc_query.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran/bcd_helper.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2sm;

namespace {

namespace param = e2sm_rc_report_param;
using copy_rec  = seams::msg_copy_record;

/// RIC Style Types of the REPORT services, as per O-RAN.WG3.E2SM-RC, Section 7.4.1.
constexpr uint16_t style_message_copy         = 1;
constexpr uint16_t style_call_process_outcome = 2;
constexpr uint16_t style_ue_information       = 4;
constexpr uint16_t style_on_demand            = 5;

/// Values of RRC-State, as per O-RAN.WG3.E2SM-RC, Section 9.3.37.
constexpr uint8_t rrc_connected = rrc_state_opts::rrc_connected;
constexpr uint8_t rrc_idle      = rrc_state_opts::rrc_idle;
constexpr uint8_t rrc_any       = rrc_state_opts::any;

/// Call process type of REPORT style 2: the procedure of a seam.
struct call_process_entry {
  e2sm_rc_call_process type;
  const char*          name;
  seams::seam_id       seam;
  uint8_t              procedure;
};

constexpr call_process_entry call_processes[] = {
    {e2sm_rc_call_process::rrc_setup,
     "RRC Setup",
     seams::seam_id::rrc_procedure,
     seams::rrc_procedure_record::procedure_setup},
    {e2sm_rc_call_process::rrc_reconfiguration,
     "RRC Reconfiguration",
     seams::seam_id::rrc_procedure,
     seams::rrc_procedure_record::procedure_reconfiguration},
    {e2sm_rc_call_process::rrc_reestablishment,
     "RRC Reestablishment",
     seams::seam_id::rrc_procedure,
     seams::rrc_procedure_record::procedure_reestablishment},
    {e2sm_rc_call_process::rrc_release,
     "RRC Release",
     seams::seam_id::rrc_procedure,
     seams::rrc_procedure_record::procedure_release},
    {e2sm_rc_call_process::ng_initial_context_setup,
     "NGAP Initial Context Setup",
     seams::seam_id::ngap_procedure,
     seams::ngap_procedure_record::procedure_initial_context_setup},
    {e2sm_rc_call_process::ng_ue_context_release,
     "NGAP UE Context Release",
     seams::seam_id::ngap_procedure,
     seams::ngap_procedure_record::procedure_ue_context_release},
    {e2sm_rc_call_process::ng_pdu_session_setup,
     "NGAP PDU Session Resource Setup",
     seams::seam_id::ngap_procedure,
     seams::ngap_procedure_record::procedure_pdu_session_resource_setup},
    {e2sm_rc_call_process::ng_pdu_session_modify,
     "NGAP PDU Session Resource Modify",
     seams::seam_id::ngap_procedure,
     seams::ngap_procedure_record::procedure_pdu_session_resource_modify},
    {e2sm_rc_call_process::ng_pdu_session_release,
     "NGAP PDU Session Resource Release",
     seams::seam_id::ngap_procedure,
     seams::ngap_procedure_record::procedure_pdu_session_resource_release},
    {e2sm_rc_call_process::e1_bearer_context_setup,
     "E1AP Bearer Context Setup",
     seams::seam_id::e1ap_bearer,
     seams::e1ap_bearer_record::procedure_bearer_context_setup},
    {e2sm_rc_call_process::e1_bearer_context_modify,
     "E1AP Bearer Context Modification",
     seams::seam_id::e1ap_bearer,
     seams::e1ap_bearer_record::procedure_bearer_context_modification},
    {e2sm_rc_call_process::e1_bearer_context_release,
     "E1AP Bearer Context Release",
     seams::seam_id::e1ap_bearer,
     seams::e1ap_bearer_record::procedure_bearer_context_release},
};

/// RAN parameters that a REPORT style serves, with their names, as per O-RAN.WG3.E2SM-RC, Section 8.2.
struct report_param_entry {
  uint64_t    id;
  const char* name;
};
constexpr report_param_entry style1_params[] = {{param::ni_message, "NI Message"},
                                                {param::rrc_message, "RRC Message"},
                                                {param::ue_id, "UE ID"}};
constexpr report_param_entry style2_params[] = {{param::current_ue_id, "Current UE ID"},
                                                {param::current_rrc_state, "Current RRC State"},
                                                {param::cell_global_id, "Cell Global ID"}};
constexpr report_param_entry style4_params[] = {{param::rrc_state_changed_to, "RRC State Changed To"}};
constexpr report_param_entry style5_params[] = {{param::ue_context_information, "UE Context Information"}};

template <size_t N>
bool serves(const report_param_entry (&params)[N], uint64_t id)
{
  return std::any_of(std::begin(params), std::end(params), [id](const auto& entry) { return entry.id == id; });
}

/// What the core knows of one UE of the CU-CP.
struct ue_entry {
  uint64_t                cu_cp_ue_index = 0;
  std::optional<uint16_t> crnti;
  std::optional<uint32_t> plmn_bcd;
  std::optional<uint64_t> nci;
  std::optional<uint32_t> gnb_cu_ue_f1ap_id;
  std::optional<uint64_t> amf_ue_ngap_id;
  std::optional<uint32_t> gnb_cu_cp_ue_e1ap_id;
  std::optional<uint8_t>  rrc_state;
};

/// Condition of a message event trigger, as per O-RAN.WG3.E2SM-RC, Section 9.2.1.1.1.
struct message_condition {
  uint32_t condition_id = 0;
  /// Interface of the message, as \c seams::msg_copy_record::interface.
  uint8_t interface = 0;
  /// Network interface message: procedure code and type, when the condition names them.
  std::optional<uint16_t> procedure_code;
  std::optional<uint8_t>  message_type;
  /// RRC message: class and position in the CHOICE of the class.
  uint8_t  rrc_class      = 0;
  uint16_t rrc_message_id = 0;
  /// Direction as seen from the E2 node, when the condition names one.
  std::optional<uint8_t> direction;
};

/// Condition of a UE information change event trigger on the RRC state, as per Section 9.2.1.1.4.
struct rrc_state_condition {
  uint32_t             condition_id = 0;
  std::vector<uint8_t> states;
};

/// Subscription request as the core reads it.
struct parsed_request {
  uint16_t                         style = 0;
  std::vector<uint64_t>            params;
  std::vector<message_condition>   messages;
  e2sm_rc_call_process             call_process = e2sm_rc_call_process::rrc_setup;
  uint32_t                         breakpoint   = 0;
  std::vector<rrc_state_condition> rrc_states;
};

template <typename T>
bool unpack_octets(T& value, span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return false;
  }
  asn1::cbit_ref bref(buffer.value());
  return asn1::unpack(value, bref) == asn1::OCUDUASN_SUCCESS;
}

template <typename T>
std::vector<uint8_t> pack_octets(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (asn1::pack(bref, value) != asn1::OCUDUASN_SUCCESS) {
    return {};
  }
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Interface of a network interface message condition, or nullopt for an interface without copies.
std::optional<uint8_t> copy_interface_of(interface_type_e type)
{
  switch (type.value) {
    case interface_type_opts::f1:
      return copy_rec::interface_f1ap;
    case interface_type_opts::ng:
      return copy_rec::interface_ngap;
    case interface_type_opts::e1:
      return copy_rec::interface_e1ap;
    case interface_type_opts::xn:
      return copy_rec::interface_xnap;
    default:
      break;
  }
  return std::nullopt;
}

/// PLMN Identity octets of TS 38.413 from the BCD form of the RAN.
std::array<uint8_t, 3> plmn_octets(uint32_t bcd)
{
  const uint16_t mcc = bcd_helper::bcd_plmn_to_mcc(bcd);
  const uint16_t mnc = bcd_helper::bcd_plmn_to_mnc(bcd);
  return {static_cast<uint8_t>(((mcc & 0xf00U) >> 8U) + (mcc & 0xf0U)),
          static_cast<uint8_t>((mcc & 0xfU) + ((mnc & 0xf00U) >> 4U)),
          static_cast<uint8_t>(((mnc & 0xfU) << 4U) + ((mnc & 0xf0U) >> 4U))};
}

void set_name(asn1::printable_string<1, 150, true, true>& field, const char* text)
{
  field.from_string(text);
}

/// Item of a RAN parameter of a report, as ELEMENT with its key flag false.
template <typename Item>
ran_param_value_c& add_element(asn1::dyn_array<Item>& list, uint64_t id)
{
  list.push_back({});
  Item& item                      = list.back();
  item.ran_param_id               = id;
  auto& element                   = item.ran_param_value_type.set_ran_p_choice_elem_false();
  element.ran_param_value_present = true;
  return element.ran_param_value;
}

class rc_report_state;

/// Receives the records of the seams on the thread of the drain worker.
class core_tap final : public seams::seam_tap
{
public:
  explicit core_tap(rc_report_state& owner_) : owner(owner_) {}
  void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override;

private:
  rc_report_state& owner;
};

/// UE Information query that waits for the thread of the core, which holds the UEs.
struct pending_query {
  e2sm_rc_query    query;
  query_completion on_answer;
};

/// One seam record that waits for the thread of the core.
struct queued_event {
  seams::seam_id            seam = seams::seam_id::count;
  seams::seam_record_header header{};
  std::vector<uint8_t>      payload;
  /// Subscription of an on-demand report, when the event is one.
  uint64_t on_demand = 0;
  /// Query to answer on the thread of the core, when the event is one.
  std::shared_ptr<pending_query> query;
};

struct registered_subscription {
  parsed_request request;
  report_sink*   sink = nullptr;
};

/// State of the core, shared with its subscriptions.
class rc_report_state
{
public:
  explicit rc_report_state(rc_report_function_core_config config_) :
    config(std::move(config_)), identity_tap(*this), copy_tap(*this)
  {
    build_definition();
    const seams::seam_id identity_seams[] = {seams::seam_id::ue_identity,
                                             seams::seam_id::rrc_procedure,
                                             seams::seam_id::ngap_procedure,
                                             seams::seam_id::e1ap_bearer};
    // [Implementation-defined] UE identities and procedures change at signalling rate: a report built from them may
    // wait this long, so that the drain worker need not wake up every poll period while nothing happens.
    identity_tap.tolerated_delay = std::chrono::milliseconds(50);
    identity_tapped              = config.seams->add_tap(identity_tap, identity_seams);
    worker                       = std::thread([this]() { run(); });
  }

  void shutdown()
  {
    std::deque<queued_event> left;
    if (identity_tapped) {
      config.seams->remove_tap(identity_tap);
    }
    {
      std::lock_guard<std::mutex> lock(arm_mutex);
      if (copy_users != 0) {
        config.seams->remove_tap(copy_tap);
        copy_users = 0;
      }
    }
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      stopping = true;
    }
    queue_cv.notify_all();
    if (worker.joinable()) {
      worker.join();
    }
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      left.swap(queue);
    }
    // Every query is answered once, the ones that the core did not reach as well.
    for (auto& event : left) {
      if (event.query != nullptr) {
        query_answer answer;
        answer.cause  = query_refusal::info_unavailable;
        answer.detail = "the RAN function stopped";
        event.query->on_answer(std::move(answer));
      }
    }
  }

  /// Reads a UE Information query and answers it from the thread of the core.
  void query(const query_request& request, query_completion on_answer)
  {
    static constexpr uint64_t served[] = {e2sm_rc_query_param::current_ue_id,
                                          e2sm_rc_query_param::current_rrc_state,
                                          e2sm_rc_query_param::cell_global_id};
    query_answer              refusal;
    auto                      parsed = e2sm_rc_read_query(request, e2sm_rc_query_style_ue_info, served, refusal);
    if (not parsed.has_value()) {
      on_answer(std::move(refusal));
      return;
    }
    if (parsed->header.associated_ue_info_present) {
      for (const auto& item : parsed->header.associated_ue_info.associated_ue_info_list) {
        if (item.ue_type.type().value != associated_ue_info_item_s::ue_type_c_::types_opts::ue_type_choice_individual or
            item.ue_type.ue_type_choice_individual().ran_param_testing.size() != 0) {
          refusal.cause  = query_refusal::invalid_request;
          refusal.detail = "only individual UEs without conditions are served in the associated UE information";
          on_answer(std::move(refusal));
          return;
        }
      }
    }
    auto pending = std::make_shared<pending_query>(pending_query{std::move(*parsed), std::move(on_answer)});
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      if (not stopping and queue.size() < config.queue_records) {
        queued_event event;
        event.query = pending;
        queue.push_back(std::move(event));
        pending = nullptr;
      }
    }
    if (pending != nullptr) {
      refusal.cause  = query_refusal::info_unavailable;
      refusal.detail = "the queue of the core is full";
      pending->on_answer(std::move(refusal));
      return;
    }
    queue_cv.notify_one();
  }

  /// Queues a record of a seam. Called by the drain worker.
  void enqueue(seams::seam_id id, const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
  {
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      if (queue.size() >= config.queue_records) {
        ++nof_dropped;
        return;
      }
      try {
        queue.push_back({id, header, std::vector<uint8_t>(payload.begin(), payload.end()), 0});
      } catch (...) {
        ++nof_dropped;
        return;
      }
    }
    queue_cv.notify_one();
  }

  /// Reads a request. Returns the cause of a refusal, or \c refusal::none.
  refusal parse(const subscription_request& request, parsed_request& parsed, std::string* detail) const;

  uint64_t add(parsed_request request, report_sink& sink)
  {
    const uint16_t style  = request.style;
    const bool     copies = style == style_message_copy;
    if (copies and not arm_copies()) {
      return 0;
    }
    uint64_t id = 0;
    {
      std::lock_guard<std::mutex> lock(subscriptions_mutex);
      id = ++last_id;
      subscriptions.emplace(id, registered_subscription{std::move(request), &sink});
    }
    if (style == style_on_demand) {
      // The report of an on-demand subscription is made once, at its start.
      {
        std::lock_guard<std::mutex> lock(queue_mutex);
        queued_event                event;
        event.on_demand = id;
        queue.push_back(std::move(event));
      }
      queue_cv.notify_one();
    }
    return id;
  }

  void remove(uint64_t id)
  {
    bool copies = false;
    {
      std::lock_guard<std::mutex> lock(subscriptions_mutex);
      auto                        it = subscriptions.find(id);
      if (it == subscriptions.end()) {
        return;
      }
      copies = it->second.request.style == style_message_copy;
      subscriptions.erase(it);
    }
    if (copies) {
      disarm_copies();
    }
  }

  function_counters counters() const noexcept
  {
    function_counters result;
    {
      std::lock_guard<std::mutex> lock(subscriptions_mutex);
      result.nof_subscriptions = static_cast<uint32_t>(subscriptions.size());
    }
    result.nof_collections = nof_collections.load(std::memory_order_relaxed);
    result.nof_indications = nof_indications.load(std::memory_order_relaxed);
    return result;
  }

  rc_report_function_core_config config;
  function_definition            definition;

private:
  bool arm_copies()
  {
    std::lock_guard<std::mutex> lock(arm_mutex);
    if (copy_users == 0) {
      const seams::seam_id ids[] = {seams::seam_id::msg_copy};
      if (not config.seams->add_tap(copy_tap, ids)) {
        return false;
      }
    }
    ++copy_users;
    return true;
  }

  void disarm_copies()
  {
    std::lock_guard<std::mutex> lock(arm_mutex);
    if (copy_users != 0 and --copy_users == 0) {
      config.seams->remove_tap(copy_tap);
    }
  }

  void build_definition();
  void run();
  void handle(const queued_event& event);
  void handle_identity(const seams::ue_identity_record& record);
  void handle_procedure(seams::seam_id seam, uint64_t ue_index, uint8_t procedure, uint8_t event, uint8_t outcome);
  void handle_copy(const copy_rec& record, span<const uint8_t> octets);
  void report_on_demand(uint64_t id);
  void answer_query(pending_query& pending);

  /// Encodes the UE ID of a UE as UEID-GNB, as per O-RAN.WG3.E2SM, Section 6.2.2.6.
  ue_id_c              make_ue_id(const ue_entry& ue) const;
  std::vector<uint8_t> make_cgi(const ue_entry& ue) const;
  void                 deliver(registered_subscription& subscription,
                               uint16_t                 style,
                               const e2sm_rc_ind_hdr_s& header,
                               const e2sm_rc_ind_msg_s& message);

  core_tap identity_tap;
  core_tap copy_tap;
  bool     identity_tapped = false;

  std::mutex arm_mutex;
  unsigned   copy_users = 0;

  std::mutex               queue_mutex;
  std::condition_variable  queue_cv;
  std::deque<queued_event> queue;
  bool                     stopping    = false;
  uint64_t                 nof_dropped = 0;

  mutable std::mutex                          subscriptions_mutex;
  std::map<uint64_t, registered_subscription> subscriptions;
  uint64_t                                    last_id = 0;

  /// UEs of the CU-CP by CU-CP UE index. Touched by the thread of the core only.
  std::map<uint64_t, ue_entry> ues;

  std::atomic<uint64_t> nof_collections{0};
  std::atomic<uint64_t> nof_indications{0};
  std::thread           worker;
};

void core_tap::on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
{
  owner.enqueue(static_cast<seams::seam_id>(header.seam), header, payload);
}

void rc_report_state::build_definition()
{
  definition.short_name  = e2sm_rc_asn1_packer::short_name;
  definition.description = e2sm_rc_asn1_packer::func_description;
  definition.oid         = e2sm_rc_asn1_packer::oid;
  definition.oid_arcs    = {1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 3};
  // Release of the E2SM ASN.1 that the information elements are generated from.
  definition.version  = "05.00";
  definition.revision = 0;

  e2sm_rc_ran_function_definition_s ran_function;
  ran_function.ran_function_name.ran_function_short_name.from_string(e2sm_rc_asn1_packer::short_name);
  ran_function.ran_function_name.ran_function_e2sm_o_id.from_string(e2sm_rc_asn1_packer::oid);
  ran_function.ran_function_name.ran_function_description.from_string(e2sm_rc_asn1_packer::func_description);

  // Event trigger styles: a style of each REPORT style, with the format of the same number (Section 7.3.1).
  ran_function.ran_function_definition_event_trigger_present = true;
  auto&      triggers                                        = ran_function.ran_function_definition_event_trigger;
  const auto add_trigger                                     = [&triggers](int64_t style, const char* name) {
    ran_function_definition_event_trigger_style_item_s item;
    item.ric_event_trigger_style_type = style;
    set_name(item.ric_event_trigger_style_name, name);
    item.ric_event_trigger_format_type = style;
    triggers.ric_event_trigger_style_list.push_back(item);
  };
  if (config.message_copy) {
    add_trigger(style_message_copy, "Message Event");
  }
  add_trigger(style_call_process_outcome, "Call Process Breakpoint");
  add_trigger(style_ue_information, "UE Information Change");
  add_trigger(style_on_demand, "On Demand");
  for (const auto& process : call_processes) {
    ran_function_definition_event_trigger_call_process_item_s item;
    item.call_process_type_id = static_cast<uint32_t>(process.type);
    set_name(item.call_process_type_name, process.name);
    for (const auto& [id, name] :
         {std::pair<uint32_t, const char*>{e2sm_rc_breakpoint_success, "Successful outcome"},
          std::pair<uint32_t, const char*>{e2sm_rc_breakpoint_failure, "Unsuccessful outcome"}}) {
      ran_function_definition_event_trigger_breakpoint_item_s breakpoint;
      breakpoint.call_process_breakpoint_id = id;
      set_name(breakpoint.call_process_breakpoint_name, name);
      item.call_process_breakpoints_list.push_back(breakpoint);
    }
    triggers.ran_call_process_types_list.push_back(item);
  }

  // REPORT styles (Section 7.4.1): action definition format 1, indication header format 1.
  ran_function.ran_function_definition_report_present = true;
  auto&      reports                                  = ran_function.ran_function_definition_report;
  const auto add_report =
      [&reports, this](int64_t style, const char* name, int64_t message_format, span<const report_param_entry> params) {
        ran_function_definition_report_item_s item;
        item.ric_report_style_type = style;
        set_name(item.ric_report_style_name, name);
        item.ric_supported_event_trigger_style_type = style;
        item.ric_report_action_format_type          = 1;
        item.ric_ind_hdr_format_type                = 1;
        item.ric_ind_msg_format_type                = message_format;
        for (const auto& entry : params) {
          report_ran_param_item_s parameter;
          parameter.ran_param_id = entry.id;
          set_name(parameter.ran_param_name, entry.name);
          if (entry.id == param::ue_context_information and style == style_on_demand) {
            // A LIST of one STRUCTURE per UE, whose members the definition names.
            auto* structure_definition = new ran_param_definition_s;
            auto& list_item            = structure_definition->ran_param_definition_choice.set_choice_list();
            ran_param_definition_choice_list_item_s ue_item;
            ue_item.ran_param_id = 1;
            set_name(ue_item.ran_param_name, "UE");
            ue_item.ran_param_definition_present = true;
            auto& members = ue_item.ran_param_definition.ran_param_definition_choice.set_choice_structure();
            for (const auto& [member_id, member_name] :
                 {std::pair<uint64_t, const char*>{param::ue_context_ue_id, "UE ID"},
                  std::pair<uint64_t, const char*>{param::ue_context_c_rnti, "C-RNTI"},
                  std::pair<uint64_t, const char*>{param::ue_context_rrc_state, "RRC State"},
                  std::pair<uint64_t, const char*>{param::ue_context_cell_global_id, "Cell Global ID"}}) {
              ran_param_definition_choice_structure_item_s member;
              member.ran_param_id = member_id;
              set_name(member.ran_param_name, member_name);
              members.ran_param_structure.push_back(member);
            }
            list_item.ran_param_list.push_back(ue_item);
            parameter.ran_param_definition.reset(structure_definition);
          }
          item.ran_report_params_list.push_back(parameter);
        }
        reports.ric_report_style_list.push_back(item);
        definition.report_styles.push_back(static_cast<uint16_t>(style));
      };
  if (config.message_copy) {
    add_report(style_message_copy, "Message Copy", 1, style1_params);
  }
  add_report(style_call_process_outcome, "Call Process Outcome", 2, style2_params);
  add_report(style_ue_information, "UE Information", 2, style4_params);
  add_report(style_on_demand, "On Demand Report", 5, style5_params);

  // QUERY style of the UE Information: query header format 1, query definition format 1, query outcome format 2.
  {
    auto*                                query = new ran_function_definition_query_s;
    ran_function_definition_query_item_s item;
    item.ric_query_style_type = e2sm_rc_query_style_ue_info;
    set_name(item.ric_query_style_name, "UE Information");
    item.ric_query_hdr_format_type        = 1;
    item.ric_query_definition_format_type = 1;
    item.ric_query_outcome_format_type    = 2;
    for (const auto& [id, name] :
         {std::pair<uint64_t, const char*>{e2sm_rc_query_param::current_ue_id, "Current UE ID"},
          std::pair<uint64_t, const char*>{e2sm_rc_query_param::current_rrc_state, "Current RRC State"},
          std::pair<uint64_t, const char*>{e2sm_rc_query_param::cell_global_id, "Cell Global ID"}}) {
      query_ran_param_item_s parameter;
      parameter.ran_param_id = id;
      set_name(parameter.ran_param_name, name);
      item.ran_query_params_list.push_back(parameter);
    }
    query->ric_query_style_list.push_back(item);
    ran_function.ran_function_definition_query.reset(query);
    definition.query_styles.push_back(static_cast<uint16_t>(e2sm_rc_query_style_ue_info));
  }

  definition.encoded = pack_octets(ran_function);
}

refusal rc_report_state::parse(const subscription_request& request, parsed_request& parsed, std::string* detail) const
{
  const auto refuse = [detail](refusal cause, std::string text) {
    if (detail != nullptr) {
      *detail = std::move(text);
    }
    return cause;
  };
  if (request.alignment.has_value()) {
    return refuse(refusal::invalid_request,
                  "the REPORT services of E2SM-RC follow events of the CU-CP: a slot grid is not served");
  }
  e2sm_rc_event_trigger_s trigger;
  if (not unpack_octets(trigger, request.event_trigger)) {
    return refuse(refusal::event_trigger_not_supported, "the event trigger definition is not an E2SM-RC one");
  }
  const auto& formats = trigger.ric_event_trigger_formats;
  switch (formats.type().value) {
    case e2sm_rc_event_trigger_s::ric_event_trigger_formats_c_::types_opts::event_trigger_format1: {
      if (not config.message_copy) {
        return refuse(refusal::event_trigger_not_supported,
                      "the node is not configured to copy messages: event trigger format 1 is not served");
      }
      parsed.style       = style_message_copy;
      const auto& format = formats.event_trigger_format1();
      if (format.global_associated_ue_info_present) {
        return refuse(refusal::event_trigger_not_supported, "global associated UE information is not evaluated");
      }
      for (const auto& item : format.msg_list) {
        if (item.associated_ue_info_present or item.associated_ue_event_present) {
          return refuse(refusal::event_trigger_not_supported,
                        "associated UE information and UE events of a message event are not evaluated");
        }
        message_condition condition;
        condition.condition_id = item.ric_event_trigger_condition_id;
        if (item.msg_direction_present) {
          condition.direction =
              item.msg_direction.value == e2sm_rc_event_trigger_format1_item_s::msg_direction_opts::incoming
                  ? copy_rec::direction_incoming
                  : copy_rec::direction_outgoing;
        }
        if (item.msg_type.type().value == msg_type_choice_c::types_opts::msg_type_choice_ni) {
          const auto& ni        = item.msg_type.msg_type_choice_ni();
          const auto  interface = copy_interface_of(ni.ni_type);
          if (not interface.has_value()) {
            return refuse(refusal::event_trigger_not_supported,
                          "the CU-CP copies the messages of the NG, Xn, F1 and E1 interfaces only");
          }
          if (ni.ni_id_present) {
            return refuse(refusal::event_trigger_not_supported, "an interface identifier is not evaluated");
          }
          condition.interface = *interface;
          if (ni.ni_msg_present) {
            condition.procedure_code = static_cast<uint16_t>(ni.ni_msg.interface_proc_id);
            condition.message_type   = static_cast<uint8_t>(ni.ni_msg.msg_type.value);
          }
        } else if (item.msg_type.type().value == msg_type_choice_c::types_opts::msg_type_choice_rrc) {
          const auto& rrc = item.msg_type.msg_type_choice_rrc().rrc_msg;
          if (rrc.rrc_type.type().value != rrc_msg_id_s::rrc_type_c_::types_opts::nr) {
            return refuse(refusal::event_trigger_not_supported, "the CU-CP copies NR RRC messages only");
          }
          const auto rrc_class = rrc.rrc_type.nr().value;
          if (rrc_class != rrc_class_nr_opts::dl_ccch and rrc_class != rrc_class_nr_opts::dl_dcch and
              rrc_class != rrc_class_nr_opts::ul_ccch and rrc_class != rrc_class_nr_opts::ul_dcch) {
            return refuse(refusal::event_trigger_not_supported,
                          "the CU-CP copies the RRC messages of DL-CCCH, DL-DCCH, UL-CCCH and UL-DCCH only");
          }
          condition.interface      = copy_rec::interface_rrc;
          condition.rrc_class      = static_cast<uint8_t>(rrc_class);
          condition.rrc_message_id = static_cast<uint16_t>(rrc.msg_id);
        } else {
          return refuse(refusal::event_trigger_not_supported, "unknown message type of a message event");
        }
        parsed.messages.push_back(condition);
      }
      if (parsed.messages.empty()) {
        return refuse(refusal::event_trigger_not_supported, "the message event names no message");
      }
      break;
    }
    case e2sm_rc_event_trigger_s::ric_event_trigger_formats_c_::types_opts::event_trigger_format2: {
      parsed.style       = style_call_process_outcome;
      const auto& format = formats.event_trigger_format2();
      if (format.associated_ue_info_present or format.associated_e2_node_info.size() != 0) {
        return refuse(refusal::event_trigger_not_supported,
                      "associated E2 node and UE information of a call process breakpoint are not evaluated");
      }
      const auto* process =
          std::find_if(std::begin(call_processes), std::end(call_processes), [&format](const auto& e) {
            return static_cast<uint32_t>(e.type) == format.ric_call_process_type_id;
          });
      if (process == std::end(call_processes) or
          (format.ric_call_process_breakpoint_id != e2sm_rc_breakpoint_success and
           format.ric_call_process_breakpoint_id != e2sm_rc_breakpoint_failure)) {
        return refuse(refusal::event_trigger_not_supported,
                      "the call process type or breakpoint is not one of the RAN function definition");
      }
      parsed.call_process = process->type;
      parsed.breakpoint   = format.ric_call_process_breakpoint_id;
      break;
    }
    case e2sm_rc_event_trigger_s::ric_event_trigger_formats_c_::types_opts::event_trigger_format4: {
      parsed.style = style_ue_information;
      for (const auto& item : formats.event_trigger_format4().ue_info_change_list) {
        if (item.associated_ue_info_present) {
          return refuse(refusal::event_trigger_not_supported, "associated UE information is not evaluated");
        }
        if (item.trigger_type.type().value != trigger_type_choice_c::types_opts::trigger_type_choice_rrc_state) {
          return refuse(refusal::event_trigger_not_supported,
                        "the UE information change trigger on the RRC state is the only one served");
        }
        rrc_state_condition condition;
        condition.condition_id = item.ric_event_trigger_condition_id;
        for (const auto& state : item.trigger_type.trigger_type_choice_rrc_state().rrc_state_list) {
          if (state.state_changed_to.value == rrc_state_opts::rrc_inactive) {
            return refuse(refusal::event_trigger_not_supported, "the CU-CP has no RRC inactive state");
          }
          condition.states.push_back(static_cast<uint8_t>(state.state_changed_to.value));
        }
        parsed.rrc_states.push_back(condition);
      }
      if (parsed.rrc_states.empty()) {
        return refuse(refusal::event_trigger_not_supported, "the UE information change trigger names no condition");
      }
      break;
    }
    case e2sm_rc_event_trigger_s::ric_event_trigger_formats_c_::types_opts::event_trigger_format5:
      parsed.style = style_on_demand;
      break;
    default:
      return refuse(refusal::event_trigger_not_supported,
                    "the event trigger format is not one of the REPORT styles that the node serves");
  }

  if (request.action_definition.empty()) {
    return refusal::none;
  }
  e2sm_rc_action_definition_s action;
  if (not unpack_octets(action, request.action_definition)) {
    return refuse(refusal::action_not_supported, "the action definition is not an E2SM-RC one");
  }
  if (action.ric_style_type != parsed.style) {
    return refuse(refusal::action_not_supported,
                  "REPORT style " + std::to_string(action.ric_style_type) + " does not take event trigger format " +
                      std::to_string(parsed.style));
  }
  if (action.ric_action_definition_formats.type().value !=
      e2sm_rc_action_definition_s::ric_action_definition_formats_c_::types_opts::action_definition_format1) {
    return refuse(refusal::action_not_supported, "the REPORT services take action definition format 1");
  }
  for (const auto& item : action.ric_action_definition_formats.action_definition_format1().ran_p_to_be_reported_list) {
    const bool known = parsed.style == style_message_copy           ? serves(style1_params, item.ran_param_id)
                       : parsed.style == style_call_process_outcome ? serves(style2_params, item.ran_param_id)
                       : parsed.style == style_ue_information       ? serves(style4_params, item.ran_param_id)
                                                                    : serves(style5_params, item.ran_param_id);
    if (not known) {
      return refuse(refusal::action_not_supported,
                    "REPORT style " + std::to_string(parsed.style) + " does not serve RAN parameter " +
                        std::to_string(item.ran_param_id));
    }
    parsed.params.push_back(item.ran_param_id);
  }
  if (parsed.params.empty()) {
    return refuse(refusal::action_not_supported, "the action definition names no RAN parameter");
  }
  return refusal::none;
}

void rc_report_state::run()
{
  std::unique_lock<std::mutex> lock(queue_mutex);
  while (true) {
    queue_cv.wait(lock, [this]() { return stopping or not queue.empty(); });
    if (stopping) {
      return;
    }
    queued_event event = std::move(queue.front());
    queue.pop_front();
    lock.unlock();
    handle(event);
    lock.lock();
  }
}

void rc_report_state::handle(const queued_event& event)
{
  if (event.on_demand != 0) {
    report_on_demand(event.on_demand);
    return;
  }
  if (event.query != nullptr) {
    answer_query(*event.query);
    return;
  }
  const auto read = [&event](auto& record) {
    if (event.payload.size() != sizeof(record)) {
      return false;
    }
    std::memcpy(&record, event.payload.data(), sizeof(record));
    return true;
  };
  switch (event.seam) {
    case seams::seam_id::ue_identity: {
      seams::ue_identity_record record;
      if (read(record)) {
        handle_identity(record);
      }
      break;
    }
    case seams::seam_id::rrc_procedure: {
      seams::rrc_procedure_record record;
      if (read(record)) {
        auto& ue          = ues[record.cu_cp_ue_index];
        ue.cu_cp_ue_index = record.cu_cp_ue_index;
        if (record.crnti != 0) {
          ue.crnti = record.crnti;
        }
        handle_procedure(
            seams::seam_id::rrc_procedure, record.cu_cp_ue_index, record.procedure, record.event, record.outcome);
      }
      break;
    }
    case seams::seam_id::ngap_procedure: {
      seams::ngap_procedure_record record;
      if (read(record)) {
        auto& ue          = ues[record.cu_cp_ue_index];
        ue.cu_cp_ue_index = record.cu_cp_ue_index;
        ue.amf_ue_ngap_id = record.amf_ue_ngap_id;
        handle_procedure(
            seams::seam_id::ngap_procedure, record.cu_cp_ue_index, record.procedure, record.event, record.outcome);
      }
      break;
    }
    case seams::seam_id::e1ap_bearer: {
      seams::e1ap_bearer_record record;
      if (read(record)) {
        auto& ue                = ues[record.cu_cp_ue_index];
        ue.cu_cp_ue_index       = record.cu_cp_ue_index;
        ue.gnb_cu_cp_ue_e1ap_id = record.gnb_cu_cp_ue_e1ap_id;
        handle_procedure(
            seams::seam_id::e1ap_bearer, record.cu_cp_ue_index, record.procedure, record.event, record.outcome);
      }
      break;
    }
    case seams::seam_id::msg_copy: {
      if (event.payload.size() < copy_rec::fixed_bytes) {
        break;
      }
      // Only the fixed part is copied out: the octets stay in the payload.
      copy_rec record;
      std::memcpy(&record, event.payload.data(), copy_rec::fixed_bytes);
      if (event.payload.size() != copy_rec::fixed_bytes + record.copied_bytes) {
        break;
      }
      handle_copy(record, span<const uint8_t>(event.payload).subspan(copy_rec::fixed_bytes, record.copied_bytes));
      break;
    }
    default:
      break;
  }
}

void rc_report_state::handle_identity(const seams::ue_identity_record& record)
{
  using rec = seams::ue_identity_record;
  if (record.source != rec::source_cu_cp or (record.valid & rec::valid_cu_cp_ue_index) == 0) {
    return;
  }
  if (record.event == rec::event_remove) {
    ues.erase(record.cu_cp_ue_index);
    return;
  }
  auto& ue          = ues[record.cu_cp_ue_index];
  ue.cu_cp_ue_index = record.cu_cp_ue_index;
  if ((record.valid & rec::valid_crnti) != 0) {
    ue.crnti = record.crnti;
  }
  if ((record.valid & rec::valid_plmn) != 0) {
    ue.plmn_bcd = record.plmn_bcd;
  }
  if ((record.valid & rec::valid_nci) != 0) {
    ue.nci = record.nci;
  }
}

ue_id_c rc_report_state::make_ue_id(const ue_entry& ue) const
{
  ue_id_c id;
  auto&   gnb = id.set_gnb_ue_id();
  // The AMF UE NGAP ID is mandatory; it is zero before the AMF assigned one.
  gnb.amf_ue_ngap_id = ue.amf_ue_ngap_id.value_or(0);
  gnb.guami.plmn_id.from_number((static_cast<uint64_t>(config.guami_plmn[0]) << 16U) |
                                (static_cast<uint64_t>(config.guami_plmn[1]) << 8U) | config.guami_plmn[2]);
  gnb.guami.amf_region_id.from_number(config.amf_region_id);
  gnb.guami.amf_set_id.from_number(config.amf_set_id);
  gnb.guami.amf_pointer.from_number(config.amf_pointer);
  if (ue.gnb_cu_ue_f1ap_id.has_value()) {
    ue_id_gnb_cu_cp_f1ap_id_item_s item;
    item.gnb_cu_ue_f1ap_id = *ue.gnb_cu_ue_f1ap_id;
    gnb.gnb_cu_ue_f1ap_id_list.push_back(item);
  }
  if (ue.gnb_cu_cp_ue_e1ap_id.has_value()) {
    ue_id_gnb_cu_cp_e1ap_id_item_s item;
    item.gnb_cu_cp_ue_e1ap_id = *ue.gnb_cu_cp_ue_e1ap_id;
    gnb.gnb_cu_cp_ue_e1ap_id_list.push_back(item);
  }
  // [Implementation-defined] The RAN UE ID is the CU-CP UE index: the key on which the seams of the node join.
  gnb.ran_ue_id_present = true;
  gnb.ran_ue_id.from_number(ue.cu_cp_ue_index);
  return id;
}

std::vector<uint8_t> rc_report_state::make_cgi(const ue_entry& ue) const
{
  if (not ue.plmn_bcd.has_value() or not ue.nci.has_value()) {
    return {};
  }
  cgi_c      cgi;
  auto&      nr   = cgi.set_nr_cgi();
  const auto plmn = plmn_octets(*ue.plmn_bcd);
  nr.plmn_id.from_number((static_cast<uint64_t>(plmn[0]) << 16U) | (static_cast<uint64_t>(plmn[1]) << 8U) | plmn[2]);
  nr.nr_cell_id.from_number(*ue.nci);
  return pack_octets(cgi);
}

void rc_report_state::deliver(registered_subscription& subscription,
                              uint16_t                 style,
                              const e2sm_rc_ind_hdr_s& header,
                              const e2sm_rc_ind_msg_s& message)
{
  const std::vector<uint8_t> header_octets  = pack_octets(header);
  const std::vector<uint8_t> message_octets = pack_octets(message);
  if (header_octets.empty() or message_octets.empty()) {
    return;
  }
  report indication;
  indication.style              = style;
  indication.indication_header  = header_octets;
  indication.indication_message = message_octets;
  indication.utc_ns             = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
  subscription.sink->on_report(indication);
  nof_indications.fetch_add(1, std::memory_order_relaxed);
}

/// Indication header format 1 with the condition that matched, as per O-RAN.WG3.E2SM-RC, Section 9.2.1.3.1.
e2sm_rc_ind_hdr_s make_header(std::optional<uint32_t> condition_id)
{
  e2sm_rc_ind_hdr_s header;
  auto&             format = header.ric_ind_hdr_formats.set_ind_hdr_format1();
  if (condition_id.has_value()) {
    format.ric_event_trigger_condition_id_present = true;
    format.ric_event_trigger_condition_id         = *condition_id;
  }
  return header;
}

void rc_report_state::handle_procedure(seams::seam_id seam,
                                       uint64_t       ue_index,
                                       uint8_t        procedure,
                                       uint8_t        event,
                                       uint8_t        outcome)
{
  // The three procedure seams share the values of their event and outcome.
  if (event != seams::rrc_procedure_record::event_completed) {
    return;
  }
  const bool success = outcome == seams::rrc_procedure_record::outcome_success;
  auto&      ue      = ues[ue_index];
  // The RRC state that a successful RRC procedure leaves the UE in.
  std::optional<uint8_t> new_state;
  if (seam == seams::seam_id::rrc_procedure and success) {
    new_state = procedure == seams::rrc_procedure_record::procedure_release ? rrc_idle : rrc_connected;
  }
  const std::optional<uint8_t> old_state = ue.rrc_state;
  if (new_state.has_value()) {
    ue.rrc_state = new_state;
  }
  nof_collections.fetch_add(1, std::memory_order_relaxed);

  const auto*    process  = std::find_if(std::begin(call_processes), std::end(call_processes), [&](const auto& entry) {
    return entry.seam == seam and entry.procedure == procedure;
  });
  const ue_entry snapshot = ue;
  if (snapshot.rrc_state == rrc_idle) {
    // A released UE leaves the table after its reports: its identity record of removal may never come.
    ues.erase(ue_index);
  }

  std::lock_guard<std::mutex> lock(subscriptions_mutex);
  for (auto& [id, subscription] : subscriptions) {
    const parsed_request& request = subscription.request;
    if (request.style == style_call_process_outcome and process != std::end(call_processes) and
        request.call_process == process->type and
        request.breakpoint == (success ? e2sm_rc_breakpoint_success : e2sm_rc_breakpoint_failure)) {
      e2sm_rc_ind_msg_s message;
      auto&             format = message.ric_ind_msg_formats.set_ind_msg_format2();
      format.ue_param_list.push_back({});
      auto& item = format.ue_param_list.back();
      item.ue_id = make_ue_id(snapshot);
      // A report whose octets find no buffer is not sent.
      bool complete = true;
      for (const uint64_t parameter : request.params) {
        if (parameter == param::current_ue_id) {
          complete =
              add_element(item.ran_p_list, parameter).set_value_oct_s().append(pack_octets(make_ue_id(snapshot))) and
              complete;
        } else if (parameter == param::current_rrc_state and snapshot.rrc_state.has_value()) {
          add_element(item.ran_p_list, parameter).set_value_int() = *snapshot.rrc_state;
        } else if (parameter == param::cell_global_id) {
          const auto cgi = make_cgi(snapshot);
          if (not cgi.empty()) {
            complete = add_element(item.ran_p_list, parameter).set_value_oct_s().append(cgi) and complete;
          }
        }
      }
      if (item.ran_p_list.size() == 0) {
        // The format needs a RAN parameter: the UE ID is always known.
        complete =
            add_element(item.ran_p_list, param::current_ue_id).set_value_oct_s().append(pack_octets(item.ue_id)) and
            complete;
      }
      if (complete) {
        deliver(subscription, style_call_process_outcome, make_header(std::nullopt), message);
      }
    } else if (request.style == style_ue_information and new_state.has_value() and new_state != old_state) {
      for (const auto& condition : request.rrc_states) {
        if (std::find_if(condition.states.begin(), condition.states.end(), [&new_state](uint8_t state) {
              return state == *new_state or state == rrc_any;
            }) == condition.states.end()) {
          continue;
        }
        e2sm_rc_ind_msg_s message;
        auto&             format = message.ric_ind_msg_formats.set_ind_msg_format2();
        format.ue_param_list.push_back({});
        auto& item                                                                = format.ue_param_list.back();
        item.ue_id                                                                = make_ue_id(snapshot);
        add_element(item.ran_p_list, param::rrc_state_changed_to).set_value_int() = *new_state;
        deliver(subscription, style_ue_information, make_header(condition.condition_id), message);
      }
    }
  }
}

void rc_report_state::handle_copy(const copy_rec& record, span<const uint8_t> octets)
{
  // The identifiers that the copy states complete what the core knows of the UE.
  std::optional<ue_entry> ue;
  if ((record.valid & copy_rec::valid_cu_cp_ue_index) != 0) {
    auto& entry          = ues[record.cu_cp_ue_index];
    entry.cu_cp_ue_index = record.cu_cp_ue_index;
    if ((record.valid & copy_rec::valid_gnb_cu_ue_f1ap_id) != 0) {
      entry.gnb_cu_ue_f1ap_id = record.gnb_cu_ue_f1ap_id;
    }
    if ((record.valid & copy_rec::valid_amf_ue_ngap_id) != 0) {
      entry.amf_ue_ngap_id = record.amf_ue_ngap_id;
    }
    if ((record.valid & copy_rec::valid_gnb_cu_cp_ue_e1ap_id) != 0) {
      entry.gnb_cu_cp_ue_e1ap_id = record.gnb_cu_cp_ue_e1ap_id;
    }
    if ((record.valid & copy_rec::valid_crnti) != 0) {
      entry.crnti = record.crnti;
    }
    ue = entry;
  }
  nof_collections.fetch_add(1, std::memory_order_relaxed);
  // A truncated copy is not the message: it is not reported over E2SM-RC.
  if ((record.flags & copy_rec::flag_truncated) != 0) {
    return;
  }
  const bool                  rrc = record.interface == copy_rec::interface_rrc;
  std::lock_guard<std::mutex> lock(subscriptions_mutex);
  for (auto& [id, subscription] : subscriptions) {
    const parsed_request& request = subscription.request;
    if (request.style != style_message_copy) {
      continue;
    }
    for (const auto& condition : request.messages) {
      if (condition.interface != record.interface or
          (condition.direction.has_value() and *condition.direction != record.direction)) {
        continue;
      }
      if (rrc and (condition.rrc_class != record.message_type or condition.rrc_message_id != record.procedure_code)) {
        continue;
      }
      if (not rrc and ((condition.procedure_code.has_value() and *condition.procedure_code != record.procedure_code) or
                       (condition.message_type.has_value() and *condition.message_type != record.message_type))) {
        continue;
      }
      e2sm_rc_ind_msg_s message;
      auto&             format = message.ric_ind_msg_formats.set_ind_msg_format1();
      // A copy whose octets find no buffer is not sent.
      bool complete = true;
      for (const uint64_t parameter : request.params) {
        if ((parameter == param::ni_message and not rrc) or (parameter == param::rrc_message and rrc)) {
          complete = add_element(format.ran_p_reported_list, parameter).set_value_oct_s().append(octets) and complete;
        } else if (parameter == param::ue_id and ue.has_value()) {
          complete = add_element(format.ran_p_reported_list, parameter)
                         .set_value_oct_s()
                         .append(pack_octets(make_ue_id(*ue))) and
                     complete;
        }
      }
      if (not complete or format.ran_p_reported_list.size() == 0) {
        continue;
      }
      deliver(subscription, style_message_copy, make_header(condition.condition_id), message);
    }
  }
}

void rc_report_state::report_on_demand(uint64_t id)
{
  std::lock_guard<std::mutex> lock(subscriptions_mutex);
  auto                        it = subscriptions.find(id);
  if (it == subscriptions.end()) {
    return;
  }
  nof_collections.fetch_add(1, std::memory_order_relaxed);
  e2sm_rc_ind_msg_s message;
  auto&             format = message.ric_ind_msg_formats.set_ind_msg_format5();
  // A report whose octets find no buffer is not sent.
  bool complete = true;
  for (const uint64_t parameter : it->second.request.params) {
    if (parameter != param::ue_context_information) {
      continue;
    }
    format.ran_p_requested_list.push_back({});
    auto& item        = format.ran_p_requested_list.back();
    item.ran_param_id = parameter;
    auto& list        = item.ran_param_value_type.set_ran_p_choice_list().ran_param_list.list_of_ran_param;
    for (const auto& [index, ue] : ues) {
      ran_param_structure_s structure;
      complete = add_element(structure.seq_of_ran_params, param::ue_context_ue_id)
                     .set_value_oct_s()
                     .append(pack_octets(make_ue_id(ue))) and
                 complete;
      if (ue.crnti.has_value()) {
        add_element(structure.seq_of_ran_params, param::ue_context_c_rnti).set_value_int() = *ue.crnti;
      }
      if (ue.rrc_state.has_value()) {
        add_element(structure.seq_of_ran_params, param::ue_context_rrc_state).set_value_int() = *ue.rrc_state;
      }
      const auto cgi = make_cgi(ue);
      if (not cgi.empty()) {
        complete =
            add_element(structure.seq_of_ran_params, param::ue_context_cell_global_id).set_value_oct_s().append(cgi) and
            complete;
      }
      list.push_back(std::move(structure));
    }
  }
  if (complete) {
    deliver(it->second, style_on_demand, make_header(std::nullopt), message);
  }
}

/// Returns true if a UE ID of the RIC names the UE: by its RAN UE ID, the CU-CP UE index, or else by its AMF UE NGAP
/// ID.
bool names_ue(const ue_id_c& id, const ue_entry& ue)
{
  if (id.type().value != ue_id_c::types_opts::gnb_ue_id) {
    return false;
  }
  const auto& gnb = id.gnb_ue_id();
  if (gnb.ran_ue_id_present) {
    return gnb.ran_ue_id.to_number() == ue.cu_cp_ue_index;
  }
  return ue.amf_ue_ngap_id.has_value() and *ue.amf_ue_ngap_id == gnb.amf_ue_ngap_id;
}

void rc_report_state::answer_query(pending_query& pending)
{
  const e2sm_rc_query& query = pending.query;
  query_answer         answer;
  // The UEs of the answer, with the UE filter ID of the associated UE information that names each.
  std::vector<std::pair<const ue_entry*, std::optional<uint32_t>>> selected;
  if (query.header.associated_ue_info_present) {
    for (const auto& item : query.header.associated_ue_info.associated_ue_info_list) {
      const ue_id_c& id = item.ue_type.ue_type_choice_individual().ue_id;
      auto           found =
          std::find_if(ues.begin(), ues.end(), [&id](const auto& entry) { return names_ue(id, entry.second); });
      if (found == ues.end()) {
        answer.cause  = query_refusal::info_unavailable;
        answer.detail = "the CU-CP does not know the UE of UE filter " + std::to_string(item.ue_filt_id);
        pending.on_answer(std::move(answer));
        return;
      }
      selected.emplace_back(&found->second, item.ue_filt_id);
    }
  } else {
    for (const auto& [index, ue] : ues) {
      selected.emplace_back(&ue, std::nullopt);
    }
  }

  e2sm_rc_query_outcome_s outcome;
  auto&                   format2  = outcome.ric_query_outcome_formats.set_query_outcome_format2();
  bool                    complete = true;
  for (const auto& [ue, filter] : selected) {
    e2sm_rc_query_outcome_format2_item_ue_s item;
    item.ue_id = make_ue_id(*ue);
    if (filter.has_value()) {
      item.ue_filt_id_present = true;
      item.ue_filt_id         = *filter;
    }
    const auto add = [&item](uint64_t id) -> ran_param_value_c& {
      item.ran_p_list.push_back({});
      auto& value                        = item.ran_p_list.back();
      value.ran_param_id                 = id;
      value.ran_param_value_type_present = true;
      auto& element                      = value.ran_param_value_type.set_ran_p_choice_elem_false();
      element.ran_param_value_present    = true;
      return element.ran_param_value;
    };
    for (const uint64_t parameter : query.params) {
      if (parameter == e2sm_rc_query_param::current_ue_id) {
        complete = add(parameter).set_value_oct_s().append(pack_octets(item.ue_id)) and complete;
      } else if (parameter == e2sm_rc_query_param::current_rrc_state and ue->rrc_state.has_value()) {
        add(parameter).set_value_int() = *ue->rrc_state;
      } else if (parameter == e2sm_rc_query_param::cell_global_id) {
        const auto cgi = make_cgi(*ue);
        if (not cgi.empty()) {
          complete = add(parameter).set_value_oct_s().append(cgi) and complete;
        }
      }
    }
    format2.ue_info_list.push_back(std::move(item));
  }
  answer.outcome = pack_octets(outcome);
  if (not complete or answer.outcome.empty()) {
    answer.outcome.clear();
    answer.cause  = query_refusal::info_unavailable;
    answer.detail = "the query outcome does not encode";
  }
  pending.on_answer(std::move(answer));
}

/// Subscription of the core.
class rc_report_subscription final : public subscription
{
public:
  rc_report_subscription(std::shared_ptr<rc_report_state> state_, uint64_t id_, uint16_t style_) :
    state(std::move(state_)), id(id_), report_style(style_)
  {
  }
  ~rc_report_subscription() override { state->remove(id); }

  uint16_t                                 style() const noexcept override { return report_style; }
  std::optional<std::chrono::microseconds> period() const noexcept override { return std::nullopt; }

private:
  std::shared_ptr<rc_report_state> state;
  uint64_t                         id;
  uint16_t                         report_style;
};

class rc_report_function_core final : public ran_function_core
{
public:
  explicit rc_report_function_core(rc_report_function_core_config config) :
    state(std::make_shared<rc_report_state>(std::move(config)))
  {
  }
  ~rc_report_function_core() override { state->shutdown(); }

  const function_definition& definition() const noexcept override { return state->definition; }

  refusal check(const subscription_request& request, std::string* detail) const override
  {
    parsed_request parsed;
    return state->parse(request, parsed, detail);
  }

  admission subscribe(const subscription_request& request, report_sink& sink) override
  {
    admission      result;
    parsed_request parsed;
    result.cause = state->parse(request, parsed, &result.detail);
    if (result.cause != refusal::none) {
      return result;
    }
    if (parsed.params.empty()) {
      result.cause  = refusal::action_not_supported;
      result.detail = "a subscription needs an action definition";
      return result;
    }
    const uint16_t style = parsed.style;
    const uint64_t id    = state->add(std::move(parsed), sink);
    if (id == 0) {
      result.cause  = refusal::resources_unavailable;
      result.detail = "seam msg.copy cannot be armed";
      return result;
    }
    result.admitted = std::make_unique<rc_report_subscription>(state, id, style);
    return result;
  }

  void query(const query_request& request, query_completion on_answer) override
  {
    state->query(request, std::move(on_answer));
  }

  function_counters counters() const noexcept override { return state->counters(); }

private:
  std::shared_ptr<rc_report_state> state;
};

} // namespace

std::shared_ptr<ran_function_core> ocudu::create_rc_report_function_core(rc_report_function_core_config config)
{
  if (config.seams == nullptr) {
    return nullptr;
  }
  return std::make_shared<rc_report_function_core>(std::move(config));
}
