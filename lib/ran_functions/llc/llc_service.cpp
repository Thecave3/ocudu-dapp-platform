// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/llc/llc_service.h"
#include "llc_control_executor.h"
#include "llc_octets.h"
#include "llc_slot_start.h"
#include "llc_srs_copy.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/instrumentation/seams/bearer_identity_map.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <numeric>
#include <thread>
#include <unordered_map>

using namespace ocudu;
using namespace ocudu::llc;
using namespace asn1::e2sm_llc;

namespace {

/// [Implementation-defined] Delay between the start of the decision of a slot and the first look for its snapshot.
constexpr std::chrono::microseconds snapshot_lead{40};
/// [Implementation-defined] Interval at which the worker looks for a snapshot that is due and not published yet.
constexpr std::chrono::microseconds snapshot_poll{50};
/// [Implementation-defined] Time after which the worker stops expecting the snapshot of a slot.
constexpr std::chrono::milliseconds snapshot_patience{5};
/// [Implementation-defined] Longest sleep of the worker while a cell has a stream.
constexpr std::chrono::milliseconds longest_sleep{20};

int64_t monotonic_now_ns() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int64_t realtime_now_ns() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// Number of slots of a frame of the given numerology.
uint32_t slots_per_frame(uint8_t numerology) noexcept
{
  return 10U << numerology;
}

/// Index of a slot within the hyper frame cycle.
uint64_t slot_index(const slot_time& slot) noexcept
{
  return (static_cast<uint64_t>(slot.hyper_sfn) * 1024U + slot.sfn) * slots_per_frame(slot.numerology) + slot.slot;
}

/// One term of the chain of an EventTrigger-UE-Info.
struct ue_filter_term {
  /// Cell of a group of UEs, or nullopt for a term that names no cell.
  std::optional<du_cell_index_t> cell;
  /// True for a group without a list of UEs: every UE of the cell of the group.
  bool every_ue = false;
  /// gNB-CU UE F1AP IDs of the UEs of the term.
  std::vector<uint64_t> ids;
  /// Connection to the next term.
  bool or_next = true;
};

/// \brief Evaluable form of an EventTrigger-UE-Info: the terms of its list, combined from left to right.
///
/// A filter without terms matches every UE.
struct ue_filter {
  std::vector<ue_filter_term> terms;

  bool matches(du_cell_index_t cell, uint64_t id) const noexcept
  {
    if (terms.empty()) {
      return true;
    }
    bool value   = false;
    bool or_prev = true;
    for (const auto& term : terms) {
      const bool in_cell = not term.cell.has_value() or *term.cell == cell;
      const bool term_value =
          in_cell and (term.every_ue or std::find(term.ids.begin(), term.ids.end(), id) != term.ids.end());
      value   = or_prev ? (value or term_value) : (value and term_value);
      or_prev = term.or_next;
    }
    return value;
  }
};

/// Condition of an event trigger of format 1 that the core evaluates.
struct trigger_condition {
  uint32_t  id = 0;
  ue_filter filter;
};

/// What a request asks for, once decoded and checked.
struct parsed_request {
  report_style style = report_style::measurements;
  /// Slot grid of the reports of style 2, per numerology of a cell.
  std::optional<slot_alignment> alignment;
  uint32_t                      period_ms = 0;
  /// Measurements of style 2, in the order of the action definition and without repetition.
  std::vector<lower_layers_meas_type_e> measurements;
  /// UEs of the reports of style 2.
  ue_filter filter;
  /// Conditions of style 1, of which the first that a UE satisfies is reported.
  std::vector<trigger_condition> conditions;
  /// Lower layers information that style 1 copies.
  lower_layers_info_type_e info_type = lower_layers_info_type_e::csi;
  /// Text that is equal for the requests that ask for the same report.
  std::string key;
};

class llc_service_impl;

/// Reports made for the subscriptions that ask for the same thing on the same cell.
struct stream {
  std::string     key;
  du_cell_index_t cell  = to_du_cell_index(0);
  report_style    style = report_style::measurements;

  // Style 2.
  uint32_t                              every = 1;
  uint32_t                              phase = 0;
  std::vector<lower_layers_meas_type_e> measurements;
  ue_filter                             filter;
  /// HARQ counters of a UE when the stream last reported.
  struct harq_base {
    uint16_t rnti  = 0;
    uint32_t acks  = 0;
    uint32_t nacks = 0;
    uint32_t dtxs  = 0;
  };
  bool                                    harq_baselined = false;
  std::unordered_map<uint16_t, harq_base> harq;

  // Style 1.
  std::vector<trigger_condition> conditions;
  lower_layers_info_type_e       info_type = lower_layers_info_type_e::csi;

  std::vector<report_sink*> sinks;
};

class subscription_impl final : public subscription
{
public:
  subscription_impl(llc_service_impl& owner_, report_sink& sink_) : owner(owner_), sink(sink_) {}
  ~subscription_impl() override;

  report_style                             style() const noexcept override { return report_style_; }
  std::optional<std::chrono::microseconds> period() const noexcept override { return period_; }

  llc_service_impl&                        owner;
  report_sink&                             sink;
  report_style                             report_style_ = report_style::measurements;
  std::optional<std::chrono::microseconds> period_;
  /// Streams that the subscription joined, one per cell.
  std::vector<stream*> streams;
  /// Seams that the subscription keeps armed.
  bool holds_csi_seam  = false;
  bool holds_srs_seam  = false;
  bool holds_rlc_seam  = false;
  bool holds_pdcp_seam = false;
};

class llc_service_impl final : public llc_service
{
public:
  explicit llc_service_impl(service_config config_);
  ~llc_service_impl() override;

  bool offers(report_style style) const noexcept override
  {
    if (config.slot_control == nullptr or cells.empty()) {
      return false;
    }
    return style == report_style::measurements or config.seams != nullptr;
  }

  bool offers(control_style style) const noexcept override { return control.offers(style); }

  const std::vector<uint8_t>& ran_function_definition(bool with_control) const noexcept override
  {
    return with_control ? definition_with_control : definition;
  }

  void execute_control(const control_request& request, control_completion on_complete) override
  {
    control.execute(request, std::move(on_complete));
  }

  void release_controller(uint64_t controller) override { control.release_controller(controller); }

  control_stats get_control_stats() const noexcept override { return control.stats(); }

  refusal check(const subscription_request& request, std::string* detail) const override
  {
    parsed_request parsed;
    std::string    text;
    const refusal  cause = parse(parsed, text, request, request.action_definition.empty());
    if (detail != nullptr) {
      *detail = std::move(text);
    }
    return cause;
  }

  admission subscribe(const subscription_request& request, report_sink& sink) override;

  void set_ue_id_resolver(ue_id_resolver* resolver_) noexcept override
  {
    {
      std::lock_guard<std::mutex> lock(mutex);
      resolver = resolver_;
      ue_ids.clear();
    }
    control.set_ue_id_resolver(resolver_);
  }

  service_stats stats() const noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    service_stats               out = counters;
    out.nof_streams                 = static_cast<uint32_t>(streams.size());
    return out;
  }

  /// Removes a subscription from its streams and releases the sources that no stream needs any more.
  void remove(subscription_impl& sub) noexcept;

private:
  struct cell_state {
    cell_config        cfg;
    slot_cell_control* control = nullptr;
    asn1::e2sm::cgi_c  cgi;
    /// Number of the next lower layers snapshot to look at. Zero before the first look.
    uint64_t next_snapshot = 0;
    /// Count of the slot of the last snapshot that the worker took.
    uint64_t last_snapshot_count = UINT64_MAX;
    /// Period of the lower layers snapshots of the cell in slots, or zero.
    uint32_t period = 0;
    /// Estimate of the slot boundaries, from the readings of the slot clock of the cell.
    slot_boundary_estimator boundaries;
  };

  /// Identity of a UE of the DU, as the reports state it.
  struct ue_identity {
    uint16_t rnti = 0;
    uint64_t id   = 0;
  };

  /// Last buffer state that the RLC entity of a logical channel reported.
  struct hol_entry {
    bool     valid         = false;
    uint64_t hol_toa_ns    = 0;
    uint32_t pending_bytes = 0;
  };

  /// Last TX window that a PDCP entity of the CU-UP reported, by CU-UP UE index and DRB.
  struct pdcp_entry {
    uint32_t buffer_bytes = 0;
    uint64_t hol_toa_ns   = 0;
    bool     hol_valid    = false;
  };

  /// CSI report that waits for the worker.
  struct queued_csi {
    seams::seam_record_header header;
    seams::uci_csi_raw_record record;
  };

  /// SRS reception that waits for the worker. It holds a slot of the bulk area of seam srs.raw.
  struct queued_srs {
    seams::seam_record_header header;
    seams::srs_raw_record     record;
  };

  struct srs_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      owner->on_srs_record(header, payload);
    }
    llc_service_impl* owner = nullptr;
  };

  /// Tap of seam ue.identity: the UE of the DU of an RNTI, which the copies of the PHY name.
  struct identity_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      static_cast<void>(header);
      owner->on_identity_record(payload);
    }
    llc_service_impl* owner = nullptr;
  };

  struct csi_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      owner->on_csi_record(header, payload);
    }
    llc_service_impl* owner = nullptr;
  };

  struct rlc_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      static_cast<void>(header);
      owner->on_rlc_record(payload);
    }
    llc_service_impl* owner = nullptr;
  };

  /// Tap of seams pdcp.dl and bearer.identity.
  struct pdcp_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      owner->on_pdcp_record(header, payload);
    }
    llc_service_impl* owner = nullptr;
  };

  refusal parse(parsed_request&             parsed,
                std::string&                detail,
                const subscription_request& request,
                bool                        trigger_only) const;
  refusal parse_ue_info(ue_filter& filter, std::string& detail, const event_trigger_ue_info_s& info) const;

  cell_state* find_cell(du_cell_index_t cell_index) noexcept
  {
    for (auto& cell : cells) {
      if (cell.cfg.cell_index == cell_index) {
        return &cell;
      }
    }
    return nullptr;
  }

  const cell_state* find_cell(const asn1::e2sm::cgi_c& cgi) const;

  /// Sets the period of the lower layers snapshots of every cell from the streams that exist. Called with the mutex.
  void update_snapshot_periods() noexcept;

  void on_csi_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept;
  void on_srs_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept;
  void on_identity_record(span<const uint8_t> payload) noexcept;
  /// Returns whether the core copies SRS: it needs the seams, of the PHY and of the DU UE manager.
  bool offers_srs() const noexcept { return config.seams != nullptr; }
  void on_rlc_record(span<const uint8_t> payload) noexcept;
  void on_pdcp_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept;
  /// Returns whether the core reports the DL PDCP buffer status.
  bool offers_pdcp() const noexcept { return config.co_located_cu_up and config.seams != nullptr; }
  /// Builds the DL PDCP buffer status of the UEs of a snapshot. Called with the mutex.
  void collect_pdcp(stream&                             target,
                    const cell_state&                   cell,
                    const slot_lower_layers_snapshot&   snap,
                    std::vector<dl_pdcp_ue_ids_item_s>& pdcp);

  void worker_loop() noexcept;
  /// Takes the snapshots that the cells published and returns the time at which to look again.
  std::chrono::steady_clock::time_point process_snapshots() noexcept;
  void                                  process_csi() noexcept;
  /// Copies the SRS receptions of the queue. The lock is released while a copy is packed.
  void process_srs(std::unique_lock<std::mutex>& lock) noexcept;
  /// Places a slot of the radio on the timeline of the slot clock of a cell. Called with the mutex.
  std::pair<slot_time, uint64_t> place_slot(cell_state& cell, uint16_t sfn, uint16_t slot, uint8_t numerology) noexcept;
  void collect(stream& target, const cell_state& cell, const slot_lower_layers_snapshot& snapshot) noexcept;
  void send_measurements(stream&                                 target,
                         const slot_lower_layers_snapshot&       snapshot,
                         const slot_time_stamp_s&                stamp,
                         uint64_t                                utc_ns,
                         span<const dl_rlc_ue_ids_item_s>        rlc,
                         span<const dl_pdcp_ue_ids_item_s>       pdcp,
                         span<const dl_harq_ue_id_item_s>        harq,
                         const std::optional<slot_time_stamp_s>& now_stamp) noexcept;
  void deliver(stream& target, const report& indication) noexcept;

  /// Returns the identifier of a UE, or nullopt when the CU has assigned none. Called with the mutex.
  std::optional<uint64_t> resolve(uint16_t ue_index, uint16_t rnti) noexcept;
  asn1::e2sm::ue_id_c     make_ue_id(const cell_state& cell, uint64_t id, uint16_t rnti) const;

  /// Reads the distance between the monotonic clock and UTC. The worker does it once per turn, so that the slots of
  /// one turn are stamped on one time scale.
  void read_utc_offset() noexcept
  {
    utc_offset_ns = realtime_now_ns() - monotonic_now_ns() -
                    std::chrono::duration_cast<std::chrono::nanoseconds>(config.host_clock_utc_offset).count();
  }

  /// UTC, in nanoseconds since the Unix epoch, of an instant of the monotonic clock.
  uint64_t utc_of(uint64_t monotonic_ns) const noexcept
  {
    const int64_t utc = static_cast<int64_t>(monotonic_ns) + utc_offset_ns;
    return utc > 0 ? static_cast<uint64_t>(utc) : 0;
  }

  /// \brief UTC, in nanoseconds since the Unix epoch, of the start on the air of a slot. Called with the mutex.
  ///
  /// \param cell Cell of the slot.
  /// \param clock Reading of the slot clock of the cell.
  /// \param distance Distance in slots from the slot of the reading to the slot.
  uint64_t slot_start_utc(const cell_state& cell, const slot_clock_reading& clock, int64_t distance) const noexcept;

  static slot_time_stamp_s make_stamp(const slot_time& slot, uint64_t utc_ns)
  {
    slot_time_stamp_s stamp;
    stamp.slot_info.sfn        = slot.sfn;
    stamp.slot_info.scs        = static_cast<slot_info_s::scs_e>(slot.numerology);
    stamp.slot_info.slot_index = static_cast<uint8_t>(slot.slot);
    stamp.slot_start_time      = to_ntp_timestamp(utc_ns);
    return stamp;
  }

  service_config          config;
  std::vector<cell_state> cells;
  std::vector<uint8_t>    definition;
  /// The definition with the CONTROL styles that the core executes. Equal to \c definition when it executes none.
  std::vector<uint8_t> definition_with_control;
  /// Executor of the CONTROL services.
  control_executor control;

  /// Serializes the subscriptions and their removal, which arm and disarm the seams.
  std::mutex admin_mutex;
  /// Protects everything below. The sinks are called with it, thus a removed subscription is not called again.
  mutable std::mutex                       mutex;
  std::condition_variable                  wake;
  bool                                     stopping = false;
  /// Number of changes of the set of streams, for the worker to notice them.
  uint64_t generation = 0;
  std::vector<std::unique_ptr<stream>>     streams;
  ue_id_resolver*                          resolver = nullptr;
  std::unordered_map<uint16_t, ue_identity> ue_ids;
  std::unordered_map<uint32_t, hol_entry>   hol;
  std::unordered_map<uint64_t, pdcp_entry>  pdcp;
  seams::bearer_identity_map                bearers;
  std::deque<queued_csi>                   csi_queue;
  std::deque<queued_srs>                    srs_queue;
  /// DU UE index of each C-RNTI of a cell, from seam ue.identity, keyed by cell and C-RNTI.
  std::unordered_map<uint32_t, uint16_t>   rnti_ues;
  service_stats                            counters;
  /// Nanoseconds to add to the monotonic clock to obtain UTC.
  int64_t utc_offset_ns = 0;
  std::unique_ptr<slot_lower_layers_snapshot> snapshot;

  /// Users of the seams. Touched with the administration mutex.
  unsigned csi_users = 0;
  unsigned srs_users  = 0;
  unsigned rlc_users  = 0;
  unsigned pdcp_users = 0;
  csi_tap  csi_seam_tap;
  srs_tap  srs_seam_tap;
  /// Tap of seam ue.identity, armed for the life of the core so that the UEs of the DU are known to the SRS copies.
  identity_tap ue_identity_seam_tap;
  rlc_tap  rlc_seam_tap;
  pdcp_tap pdcp_seam_tap;
  /// Tap of seam bearer.identity, armed for the life of the core so that the DRBs set up before a subscription are
  /// known to it.
  pdcp_tap identity_seam_tap;

  std::thread worker;
};

// ---------------------------------------------------------------------------
// Requests
// ---------------------------------------------------------------------------

refusal
llc_service_impl::parse_ue_info(ue_filter& filter, std::string& detail, const event_trigger_ue_info_s& info) const
{
  filter.terms.clear();
  for (const auto& item : info.ue_info_list) {
    ue_filter_term term;
    const auto     take_ue = [&term, &detail](const asn1::e2sm::ue_id_c& ue_id) {
      if (ue_id.type().value != asn1::e2sm::ue_id_c::types::gnb_du_ue_id) {
        detail = "a UE is identified by another alternative of UEID than gNB-DU-UEID, which a DU cannot match";
        return false;
      }
      term.ids.push_back(ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
      return true;
    };
    if (const auto* individual = std::get_if<asn1::e2sm::ue_id_c>(&item.ue_type)) {
      if (not take_ue(*individual)) {
        return refusal::event_trigger_not_supported;
      }
    } else {
      const auto& group = std::get<group_of_ues_s>(item.ue_type);
      if (not group.cell_global_id.has_value() and group.ue_id_list.empty()) {
        detail = "a group of UEs names neither a cell nor a UE";
        return refusal::event_trigger_not_supported;
      }
      if (group.cell_global_id.has_value()) {
        const cell_state* cell = find_cell(*group.cell_global_id);
        if (cell == nullptr) {
          detail = "a group of UEs names a cell that the DU does not serve";
          return refusal::event_trigger_not_supported;
        }
        term.cell = cell->cfg.cell_index;
      }
      term.every_ue = group.ue_id_list.empty();
      for (const auto& ue_id : group.ue_id_list) {
        if (not take_ue(ue_id)) {
          return refusal::event_trigger_not_supported;
        }
      }
    }
    // The grammar leaves the connection of an item without Logical OR open. Two items that each name UEs cannot both
    // hold for one UE, thus it is read as "or".
    term.or_next = not item.logical_or.has_value() or *item.logical_or == logical_or_e::true_value;
    filter.terms.push_back(std::move(term));
  }
  return refusal::none;
}

const llc_service_impl::cell_state* llc_service_impl::find_cell(const asn1::e2sm::cgi_c& cgi) const
{
  if (cgi.type().value != asn1::e2sm::cgi_c::types::nr_cgi) {
    return nullptr;
  }
  for (const auto& cell : cells) {
    const auto& own = cell.cgi.nr_cgi();
    if (own.plmn_id.to_number() == cgi.nr_cgi().plmn_id.to_number() and
        own.nr_cell_id.to_number() == cgi.nr_cgi().nr_cell_id.to_number()) {
      return &cell;
    }
  }
  return nullptr;
}

refusal llc_service_impl::parse(parsed_request&             parsed,
                                std::string&                detail,
                                const subscription_request& request,
                                bool                        trigger_only) const
{
  if (request.cell.has_value() and
      std::none_of(cells.begin(), cells.end(), [&request](const cell_state& cell) {
        return cell.cfg.cell_index == *request.cell;
      })) {
    detail = "the request names a cell that the DU does not serve";
    return refusal::invalid_request;
  }

  e2sm_llc_event_trigger_s trigger;
  if (not unpack_octets(trigger, request.event_trigger)) {
    detail = "the event trigger definition is not an E2SM-LLC-EventTrigger";
    return refusal::event_trigger_not_supported;
  }
  std::vector<uint8_t> filter_octets;
  if (const auto* periodic = std::get_if<e2sm_llc_event_trigger_format2_s>(&trigger.ric_event_trigger_formats)) {
    parsed.style = report_style::measurements;
    if (not offers(report_style::measurements)) {
      detail = "event trigger style 2 is not served: the DU has no slot control plane";
      return refusal::event_trigger_not_supported;
    }
    parsed.period_ms = periodic->report_period;
    if (periodic->associated_ue_info.has_value()) {
      const refusal cause = parse_ue_info(parsed.filter, detail, *periodic->associated_ue_info);
      if (cause != refusal::none) {
        return cause;
      }
      if (not pack_octets(filter_octets, *periodic->associated_ue_info)) {
        detail = "the associated UE information cannot be encoded";
        return refusal::event_trigger_not_supported;
      }
    }
    if (request.alignment.has_value()) {
      if (request.alignment->every_n_slots == 0 or request.alignment->every_n_slots > 65535 or
          request.alignment->phase >= request.alignment->every_n_slots) {
        detail = "the slot alignment needs a period of 1 to 65535 slots and a phase below the period";
        return refusal::invalid_request;
      }
      parsed.alignment = request.alignment;
    }
  } else {
    const auto& event = std::get<e2sm_llc_event_trigger_format1_s>(trigger.ric_event_trigger_formats);
    parsed.style      = report_style::information_copy;
    if (not offers(report_style::information_copy)) {
      detail = "event trigger style 1 is not served: the DU has no seam drain worker";
      return refusal::event_trigger_not_supported;
    }
    if (request.alignment.has_value()) {
      detail = "a report that follows events cannot be slot aligned";
      return refusal::invalid_request;
    }
    ue_filter global;
    if (event.global_associated_ue_info.has_value()) {
      const refusal cause = parse_ue_info(global, detail, *event.global_associated_ue_info);
      if (cause != refusal::none) {
        return cause;
      }
    }
    for (size_t i = 0; i != event.msg_list.size(); ++i) {
      const auto& item = event.msg_list[i];
      if (item.lower_layers_info_type == lower_layers_info_type_e::srs and not offers_srs()) {
        detail = "the event trigger names SRS, of which the DU makes no copy";
        return refusal::event_trigger_not_supported;
      }
      // The copy of an action definition is of one type of information, whose arrival triggers it.
      if (i == 0) {
        parsed.info_type = item.lower_layers_info_type;
      } else if (item.lower_layers_info_type != parsed.info_type) {
        detail = "the event trigger names both SRS and CSI; the DU copies the information whose arrival triggers it, "
                 "of the one type of the action definition";
        return refusal::event_trigger_not_supported;
      }
      // The arrival of the information of one UE and of another are events of different instants: their conjunction
      // has no instant at which to report.
      if (i + 1 != event.msg_list.size() and item.logical_or.has_value() and
          *item.logical_or == logical_or_e::false_value) {
        detail = "the event trigger connects two events by \"and\", which the DU does not evaluate";
        return refusal::event_trigger_not_supported;
      }
      trigger_condition condition;
      condition.id = item.ric_event_trigger_condition_id;
      if (event.global_associated_ue_info.has_value()) {
        // The global UE information overrides that of the events, as per O-RAN.WG3.TS.E2SM-LLC, Section 7.3.2.
        condition.filter = global;
      } else if (item.associated_ue_info.has_value()) {
        const refusal cause = parse_ue_info(condition.filter, detail, *item.associated_ue_info);
        if (cause != refusal::none) {
          return cause;
        }
      }
      parsed.conditions.push_back(std::move(condition));
    }
    filter_octets.assign(request.event_trigger.begin(), request.event_trigger.end());
  }
  if (trigger_only) {
    return refusal::none;
  }

  e2sm_llc_action_definition_s action;
  if (not unpack_octets(action, request.action_definition)) {
    detail = "the action definition is not an E2SM-LLC-ActionDefinition";
    return refusal::action_not_supported;
  }
  if (const auto* copy = std::get_if<e2sm_llc_action_definition_format1_s>(&action.ric_action_definition_formats)) {
    if (action.ric_style_type != 1) {
      detail = "action definition format 1 belongs to REPORT style 1";
      return refusal::action_not_supported;
    }
    if (parsed.style != report_style::information_copy) {
      detail = "REPORT style 1 is initiated by event trigger style 1";
      return refusal::action_not_supported;
    }
    if (copy->lower_layers_info_type != parsed.info_type) {
      const auto name = [](lower_layers_info_type_e type) {
        return type == lower_layers_info_type_e::srs ? std::string("SRS") : std::string("CSI");
      };
      detail = "the action definition copies " + name(copy->lower_layers_info_type) + " and the event trigger names " +
               name(parsed.info_type) + ": the DU copies the information whose arrival triggers the report";
      return refusal::action_not_supported;
    }
  } else {
    const auto& list = std::get<e2sm_llc_action_definition_format2_s>(action.ric_action_definition_formats);
    if (action.ric_style_type != 2) {
      detail = "action definition format 2 belongs to REPORT style 2";
      return refusal::action_not_supported;
    }
    if (parsed.style != report_style::measurements) {
      detail = "REPORT style 2 is initiated by event trigger style 2";
      return refusal::action_not_supported;
    }
    for (const auto type : list.meas_to_report_list) {
      if (type == lower_layers_meas_type_e::dl_pdcp_buffer_status and not offers_pdcp()) {
        detail = "the DU does not run with its CU-UP and reports no DL PDCP buffer status";
        return refusal::action_not_supported;
      }
      if (std::find(parsed.measurements.begin(), parsed.measurements.end(), type) == parsed.measurements.end()) {
        parsed.measurements.push_back(type);
      }
    }
  }

  // Requests with the same key, on the same slot grid of a cell, share their reports.
  parsed.key = std::to_string(static_cast<unsigned>(parsed.style)) + ":";
  if (parsed.style == report_style::information_copy) {
    parsed.key += parsed.info_type == lower_layers_info_type_e::srs ? "srs" : "csi";
  }
  for (const auto type : parsed.measurements) {
    parsed.key += static_cast<char>('0' + static_cast<unsigned>(type));
  }
  parsed.key += ":";
  parsed.key.append(filter_octets.begin(), filter_octets.end());
  return refusal::none;
}

admission llc_service_impl::subscribe(const subscription_request& request, report_sink& sink)
{
  parsed_request parsed;
  admission      result;
  result.cause = parse(parsed, result.detail, request, false);
  if (result.cause != refusal::none) {
    return result;
  }

  // The subscription is declared before the lock that its destructor takes when the request fails.
  auto created           = std::make_unique<subscription_impl>(*this, sink);
  created->report_style_ = parsed.style;
  const bool wants_rlc =
      std::find(parsed.measurements.begin(), parsed.measurements.end(), lower_layers_meas_type_e::dl_rlc_buffer_status) !=
      parsed.measurements.end();
  const bool wants_pdcp = std::find(parsed.measurements.begin(),
                                    parsed.measurements.end(),
                                    lower_layers_meas_type_e::dl_pdcp_buffer_status) != parsed.measurements.end();
  {
    std::lock_guard<std::mutex> admin(admin_mutex);

    // The seams are armed before the subscription can receive, and without the mutex that their taps take.
    if (parsed.style == report_style::information_copy and parsed.info_type == lower_layers_info_type_e::srs) {
      if (srs_users == 0) {
        // The bulk area of the seam is reserved before the seam is armed, so that the PHY finds it.
        const seams::seam_id ids[] = {seams::seam_id::srs_raw};
        if (seams::seam_bulk_area::reserve(
                seams::seam_id::srs_raw, seams::srs_raw_bulk_slots, seams::srs_raw_max_bytes) == nullptr) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "the bulk area of seam srs.raw cannot be allocated";
        } else if (not config.seams->add_tap(srs_seam_tap, ids)) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "seam srs.raw cannot be armed";
        }
      }
      if (result.cause == refusal::none) {
        ++srs_users;
        created->holds_srs_seam = true;
      }
    } else if (parsed.style == report_style::information_copy) {
      if (csi_users == 0) {
        const seams::seam_id ids[] = {seams::seam_id::uci_csi_raw};
        if (not config.seams->add_tap(csi_seam_tap, ids)) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "seam uci.csi_raw cannot be armed";
        }
      }
      if (result.cause == refusal::none) {
        ++csi_users;
        created->holds_csi_seam = true;
      }
    } else if (wants_rlc and config.seams != nullptr) {
      if (rlc_users == 0) {
        const seams::seam_id ids[] = {seams::seam_id::rlc_dl_buffer_state};
        if (not config.seams->add_tap(rlc_seam_tap, ids)) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "seam rlc.dl_buffer_state cannot be armed";
        }
      }
      if (result.cause == refusal::none) {
        ++rlc_users;
        created->holds_rlc_seam = true;
      }
    }
    if (wants_pdcp and result.cause == refusal::none) {
      if (pdcp_users == 0) {
        const seams::seam_id ids[] = {seams::seam_id::pdcp_dl};
        if (not config.seams->add_tap(pdcp_seam_tap, ids)) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "seam pdcp.dl cannot be armed";
        }
      }
      if (result.cause == refusal::none) {
        ++pdcp_users;
        created->holds_pdcp_seam = true;
      }
    }

    if (result.cause == refusal::none) {
      std::lock_guard<std::mutex> lock(mutex);
      for (auto& cell : cells) {
        if (request.cell.has_value() and *request.cell != cell.cfg.cell_index) {
          continue;
        }
        // A millisecond holds two to the power of the numerology slots.
        const uint32_t every = parsed.style != report_style::measurements
                                   ? 0
                                   : parsed.alignment.has_value()
                                         ? parsed.alignment->every_n_slots
                                         : parsed.period_ms << to_numerology_value(cell.cfg.scs);
        const uint32_t    phase = parsed.alignment.has_value() ? parsed.alignment->phase : 0;
        const std::string key   = std::to_string(static_cast<unsigned>(cell.cfg.cell_index)) + "/" +
                                  std::to_string(every) + "+" + std::to_string(phase) + "/" + parsed.key;
        stream*           found = nullptr;
        for (auto& candidate : streams) {
          if (candidate->key == key) {
            found = candidate.get();
            break;
          }
        }
        if (found == nullptr) {
          auto made   = std::make_unique<stream>();
          made->key   = key;
          made->cell  = cell.cfg.cell_index;
          made->style = parsed.style;
          if (parsed.style == report_style::measurements) {
            made->every        = every;
            made->phase        = phase;
            made->measurements = parsed.measurements;
            made->filter       = parsed.filter;
          } else {
            made->conditions = parsed.conditions;
            made->info_type  = parsed.info_type;
          }
          found = made.get();
          streams.push_back(std::move(made));
        }
        found->sinks.push_back(&sink);
        created->streams.push_back(found);
        if (parsed.style == report_style::measurements) {
          const uint64_t slot_us = 1000U >> to_numerology_value(cell.cfg.scs);
          created->period_       = std::chrono::microseconds(found->every * slot_us);
        }
      }
      update_snapshot_periods();
      for (const auto& cell : cells) {
        if (cell.period != 0 and cell.control == nullptr) {
          result.cause  = refusal::resources_unavailable;
          result.detail = "the lower layers snapshots of a cell cannot be allocated";
        }
      }
      ++generation;
    }
  }
  wake.notify_all();
  if (result.cause != refusal::none) {
    // The destructor of the subscription undoes what was reserved.
    return result;
  }
  result.admitted = std::move(created);
  return result;
}

subscription_impl::~subscription_impl()
{
  owner.remove(*this);
}

void llc_service_impl::remove(subscription_impl& sub) noexcept
{
  std::lock_guard<std::mutex> admin(admin_mutex);
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (stream* joined : sub.streams) {
      auto it = std::find(joined->sinks.begin(), joined->sinks.end(), &sub.sink);
      if (it != joined->sinks.end()) {
        joined->sinks.erase(it);
      }
    }
    streams.erase(std::remove_if(streams.begin(),
                                 streams.end(),
                                 [](const std::unique_ptr<stream>& item) { return item->sinks.empty(); }),
                  streams.end());
    update_snapshot_periods();
    ++generation;
  }
  // The taps are removed without the mutex: the drain worker may be in one of them.
  if (sub.holds_csi_seam and csi_users != 0 and --csi_users == 0) {
    config.seams->remove_tap(csi_seam_tap);
    std::lock_guard<std::mutex> lock(mutex);
    csi_queue.clear();
  }
  if (sub.holds_srs_seam and srs_users != 0 and --srs_users == 0) {
    config.seams->remove_tap(srs_seam_tap);
    std::lock_guard<std::mutex> lock(mutex);
    if (seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw)) {
      for (const auto& queued : srs_queue) {
        area->discard(queued.record.bulk_slot, queued.record.bulk_generation);
      }
    }
    srs_queue.clear();
  }
  if (sub.holds_rlc_seam and rlc_users != 0 and --rlc_users == 0) {
    config.seams->remove_tap(rlc_seam_tap);
    std::lock_guard<std::mutex> lock(mutex);
    hol.clear();
  }
  if (sub.holds_pdcp_seam and pdcp_users != 0 and --pdcp_users == 0) {
    config.seams->remove_tap(pdcp_seam_tap);
    std::lock_guard<std::mutex> lock(mutex);
    pdcp.clear();
  }
  sub.holds_csi_seam  = false;
  sub.holds_srs_seam  = false;
  sub.holds_rlc_seam  = false;
  sub.holds_pdcp_seam = false;
  sub.streams.clear();
}

void llc_service_impl::update_snapshot_periods() noexcept
{
  for (auto& cell : cells) {
    uint32_t period = 0;
    for (const auto& item : streams) {
      if (item->style == report_style::measurements and item->cell == cell.cfg.cell_index) {
        // Every slot of the grid of the stream is a multiple of this.
        period = std::gcd(period, std::gcd(item->every, item->phase));
      }
    }
    if (period == cell.period) {
      continue;
    }
    if (cell.control == nullptr) {
      cell.control = config.slot_control->cell(cell.cfg.cell_index);
    }
    if (cell.control == nullptr or not cell.control->set_lower_layers_snapshot_period(period)) {
      cell.control = nullptr;
      cell.period  = period;
      continue;
    }
    if (cell.period == 0) {
      // The snapshots that the cell kept from an earlier period are not for the streams of this one.
      cell.next_snapshot = cell.control->nof_lower_layers_snapshots() + 1;
    }
    cell.period = period;
  }
}

// ---------------------------------------------------------------------------
// Sources
// ---------------------------------------------------------------------------

void llc_service_impl::on_csi_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
{
  if (payload.size() != sizeof(seams::uci_csi_raw_record)) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (csi_queue.size() >= config.csi_queue_records) {
      csi_queue.pop_front();
      ++counters.nof_dropped_csi;
    }
    try {
      csi_queue.emplace_back();
    } catch (...) {
      ++counters.nof_dropped_csi;
      return;
    }
    csi_queue.back().header = header;
    std::memcpy(&csi_queue.back().record, payload.data(), sizeof(seams::uci_csi_raw_record));
  }
  wake.notify_all();
}

void llc_service_impl::on_srs_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
{
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  if (payload.size() != sizeof(seams::srs_raw_record) or area == nullptr) {
    return;
  }
  queued_srs queued;
  queued.header = header;
  std::memcpy(&queued.record, payload.data(), sizeof(queued.record));
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (srs_queue.size() >= config.srs_queue_records) {
      // The oldest reception goes, and gives its slot back to the PHY.
      area->discard(srs_queue.front().record.bulk_slot, srs_queue.front().record.bulk_generation);
      srs_queue.pop_front();
      ++counters.nof_dropped_srs;
    }
    try {
      srs_queue.push_back(queued);
    } catch (...) {
      area->discard(queued.record.bulk_slot, queued.record.bulk_generation);
      ++counters.nof_dropped_srs;
      return;
    }
  }
  wake.notify_all();
}

void llc_service_impl::on_identity_record(span<const uint8_t> payload) noexcept
{
  seams::ue_identity_record record;
  if (payload.size() != sizeof(record)) {
    return;
  }
  std::memcpy(&record, payload.data(), sizeof(record));
  constexpr uint16_t needed = seams::ue_identity_record::valid_du_ue_index | seams::ue_identity_record::valid_crnti |
                              seams::ue_identity_record::valid_pcell_index;
  if (record.source != seams::ue_identity_record::source_du or (record.valid & needed) != needed) {
    return;
  }
  const uint32_t              key = (static_cast<uint32_t>(record.pcell_index) << 16U) | record.crnti;
  std::lock_guard<std::mutex> lock(mutex);
  try {
    if (record.event == seams::ue_identity_record::event_remove) {
      auto it = rnti_ues.find(key);
      if (it != rnti_ues.end() and it->second == record.du_ue_index) {
        rnti_ues.erase(it);
      }
      return;
    }
    if (record.event == seams::ue_identity_record::event_update) {
      // A new C-RNTI replaces the one of the UE.
      for (auto it = rnti_ues.begin(); it != rnti_ues.end();) {
        it = it->second == record.du_ue_index ? rnti_ues.erase(it) : std::next(it);
      }
    }
    rnti_ues[key] = static_cast<uint16_t>(record.du_ue_index);
  } catch (...) {
  }
}

void llc_service_impl::on_rlc_record(span<const uint8_t> payload) noexcept
{
  seams::rlc_dl_buffer_state_record record;
  if (payload.size() != sizeof(record)) {
    return;
  }
  std::memcpy(&record, payload.data(), sizeof(record));
  std::lock_guard<std::mutex> lock(mutex);
  try {
    hol_entry& entry    = hol[(static_cast<uint32_t>(record.du_ue_index) << 8U) | record.lcid];
    entry.valid         = (record.flags & seams::rlc_dl_buffer_state_record::flag_hol_toa_valid) != 0;
    entry.hol_toa_ns    = record.hol_toa_monotonic_ns;
    entry.pending_bytes = record.pending_bytes;
  } catch (...) {
  }
}

void llc_service_impl::on_pdcp_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
{
  try {
    if (header.seam == static_cast<uint16_t>(seams::seam_id::bearer_identity)) {
      seams::bearer_identity_record record;
      if (payload.size() != sizeof(record)) {
        return;
      }
      std::memcpy(&record, payload.data(), sizeof(record));
      std::lock_guard<std::mutex> lock(mutex);
      bearers.on_record(record);
      if (record.source == seams::bearer_identity_record::source_cu_up and
          record.event == seams::bearer_identity_record::event_removal) {
        pdcp.erase((static_cast<uint64_t>(record.ue_index) << 8U) | record.drb_id);
      }
      return;
    }
    seams::pdcp_dl_record record;
    if (payload.size() != sizeof(record)) {
      return;
    }
    std::memcpy(&record, payload.data(), sizeof(record));
    // The SRBs, which the CU-CP hosts, are not part of the PDCP buffer status.
    if (record.rb_type != seams::l2_rb_drb) {
      return;
    }
    const uint64_t              key = (static_cast<uint64_t>(record.ue_index) << 8U) | record.rb_id;
    std::lock_guard<std::mutex> lock(mutex);
    if ((record.flags & seams::pdcp_dl_record::flag_stopped) != 0) {
      pdcp.erase(key);
      return;
    }
    pdcp_entry& entry  = pdcp[key];
    entry.buffer_bytes = record.buffer_bytes;
    entry.hol_valid    = (record.flags & seams::pdcp_dl_record::flag_hol_valid) != 0;
    entry.hol_toa_ns   = record.hol_toa_ns;
  } catch (...) {
  }
}

void llc_service_impl::collect_pdcp(stream&                             target,
                                    const cell_state&                   cell,
                                    const slot_lower_layers_snapshot&   snap,
                                    std::vector<dl_pdcp_ue_ids_item_s>& out)
{
  // DRB of a UE of the DU with the PDCP state of its entity in the CU-UP.
  struct drb_state {
    uint8_t           drb_id;
    uint8_t           lcid;
    const pdcp_entry* entry;
  };
  // DRBs of each UE of the DU, joined through the F1-U tunnels that seam bearer.identity reported.
  std::unordered_map<uint16_t, std::vector<drb_state>> by_ue;
  for (const auto& [key, entry] : pdcp) {
    const auto bearer = bearers.find(static_cast<uint32_t>(key >> 8U), static_cast<uint8_t>(key & 0xffU));
    if (not bearer.has_value()) {
      ++counters.nof_unattributed_pdcp;
      continue;
    }
    if (bearer->drb_id < 1 or bearer->drb_id > 32) {
      continue;
    }
    by_ue[bearer->du_ue_index].push_back({bearer->drb_id, bearer->lcid, &entry});
  }
  for (unsigned i = 0; i != snap.nof_ues; ++i) {
    const slot_lower_layers_ue& ue         = snap.ues[i];
    auto                        bearers_of = by_ue.find(ue.ue_index);
    if (bearers_of == by_ue.end()) {
      continue;
    }
    const auto id = resolve(ue.ue_index, ue.rnti);
    if (not id.has_value() or not target.filter.matches(cell.cfg.cell_index, *id)) {
      continue;
    }
    std::sort(bearers_of->second.begin(), bearers_of->second.end(), [](const auto& a, const auto& b) {
      return a.drb_id < b.drb_id;
    });
    if (bearers_of->second.size() > maxnoof_ue_bearers) {
      bearers_of->second.resize(maxnoof_ue_bearers);
    }
    dl_pdcp_ue_ids_item_s item;
    item.ue_id = make_ue_id(cell, *id, ue.rnti);
    for (const drb_state& drb : bearers_of->second) {
      // The packet delay budget of the DRB is that of the 5QI of its logical channel, which the scheduler holds.
      std::optional<uint16_t> pdb_ms;
      for (unsigned l = 0; l != ue.nof_lcs and ue.first_lc + l < snap.nof_lcs; ++l) {
        const slot_lower_layers_lc& lc = snap.lcs[ue.first_lc + l];
        if (lc.lcid == drb.lcid and (lc.flags & slot_lower_layers_lc::flag_pdb_valid) != 0) {
          pdb_ms = lc.pdb_ms;
        }
      }
      // The time to live of the head-of-line SDU is what is left of the packet delay budget, in units of 0.5 ms, as
      // per O-RAN.WG3.TS.E2SM-LLC, Section 8.3.22. At most 1023, the bound of the table of that section, as for the
      // RLC (8.3.21): the module allows 1032, which a value within both bounds satisfies. A DRB without a budget, whose
      // 5QI is not standardised, has no budget to violate: the largest value.
      const pdcp_entry& entry = *drb.entry;
      uint64_t          ttl   = max_hol_time_to_live;
      if (pdb_ms.has_value()) {
        const uint64_t budget = static_cast<uint64_t>(*pdb_ms) * 2U;
        const uint64_t age = entry.hol_valid and entry.buffer_bytes != 0 and snap.clock.monotonic_ns > entry.hol_toa_ns
                                 ? (snap.clock.monotonic_ns - entry.hol_toa_ns) / 500'000U
                                 : 0;
        ttl                = budget > age ? budget - age : 0;
      }
      dl_pdcp_ue_bearers_item_s bearer;
      bearer.drb_id                   = drb.drb_id;
      bearer.dl_pdcp_buffer_occupancy = entry.buffer_bytes;
      bearer.dl_pdcp_hol_time_to_live = static_cast<uint16_t>(std::min<uint64_t>(ttl, max_hol_time_to_live));
      item.dl_pdcp_ue_bearers_list.push_back(bearer);
    }
    out.push_back(std::move(item));
  }
}

std::optional<uint64_t> llc_service_impl::resolve(uint16_t ue_index, uint16_t rnti) noexcept
{
  auto it = ue_ids.find(ue_index);
  if (it != ue_ids.end() and it->second.rnti == rnti) {
    return it->second.id;
  }
  if (resolver == nullptr or ue_index >= MAX_NOF_DU_UES) {
    return std::nullopt;
  }
  const auto id = resolver->gnb_cu_ue_f1ap_id(to_du_ue_index(ue_index));
  if (not id.has_value()) {
    return std::nullopt;
  }
  try {
    ue_ids[ue_index] = {rnti, *id};
  } catch (...) {
  }
  return id;
}

asn1::e2sm::ue_id_c llc_service_impl::make_ue_id(const cell_state& cell, uint64_t id, uint16_t rnti) const
{
  asn1::e2sm::ue_id_c ue_id;
  ue_id.set(asn1::e2sm::ue_id_c::types::gnb_du_ue_id);
  ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id = id;
  if (config.ue_id_with_cell_rnti) {
    auto* cell_rnti           = new asn1::e2sm::cell_rnti_s();
    cell_rnti->c_rnti         = rnti;
    cell_rnti->cell_global_id = cell.cgi;
    ue_id.gnb_du_ue_id().cell_rnti = asn1::copy_ptr<asn1::e2sm::cell_rnti_s>(cell_rnti);
  }
  return ue_id;
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------

void llc_service_impl::worker_loop() noexcept
{
  std::unique_lock<std::mutex> lock(mutex);
  while (not stopping) {
    if (streams.empty()) {
      wake.wait(lock, [this]() { return stopping or not streams.empty(); });
      continue;
    }
    read_utc_offset();
    process_csi();
    process_srs(lock);
    const auto     next = process_snapshots();
    const uint64_t seen = generation;
    wake.wait_until(lock, next, [this, seen]() {
      return stopping or not csi_queue.empty() or not srs_queue.empty() or generation != seen;
    });
  }
}

std::chrono::steady_clock::time_point llc_service_impl::process_snapshots() noexcept
{
  const int64_t now_ns  = monotonic_now_ns();
  int64_t       wake_ns = now_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(longest_sleep).count();
  for (auto& cell : cells) {
    if (cell.period == 0 or cell.control == nullptr) {
      continue;
    }
    const uint64_t published = cell.control->nof_lower_layers_snapshots();
    if (cell.next_snapshot == 0) {
      cell.next_snapshot = published + 1;
    }
    if (published >= cell.next_snapshot + SLOT_LOWER_LAYERS_HISTORY) {
      // Further behind than the cell keeps snapshots.
      counters.nof_missed_snapshots += published - SLOT_LOWER_LAYERS_HISTORY + 1 - cell.next_snapshot;
      cell.next_snapshot = published - SLOT_LOWER_LAYERS_HISTORY + 1;
    }
    for (; cell.next_snapshot <= published; ++cell.next_snapshot) {
      if (not cell.control->read_lower_layers_snapshot(cell.next_snapshot, *snapshot)) {
        ++counters.nof_missed_snapshots;
        continue;
      }
      cell.last_snapshot_count = snapshot->clock.slot_count;
      cell.boundaries.observe(snapshot->clock);
      const uint64_t index = slot_index(snapshot->clock.slot);
      for (auto& item : streams) {
        if (item->style == report_style::measurements and item->cell == cell.cfg.cell_index and
            index % item->every == item->phase) {
          collect(*item, cell, *snapshot);
        }
      }
    }

    // Time of the next look: shortly after the scheduler starts to decide the next slot of the grid of the cell.
    const int64_t      slot_ns = 1'000'000LL >> to_numerology_value(cell.cfg.scs);
    slot_clock_reading clock;
    int64_t            next_ns = now_ns + 1'000'000LL;
    if (cell.control->read_clock(clock) and clock.slot.valid()) {
      cell.boundaries.observe(clock);
      const uint64_t index   = slot_index(clock.slot);
      const int64_t  elapsed = now_ns - static_cast<int64_t>(clock.monotonic_ns);
      if (index % cell.period == 0 and cell.last_snapshot_count != clock.slot_count and
          elapsed < std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot_patience).count()) {
        // The scheduler is deciding a slot of the grid: its snapshot is about to be published.
        next_ns = now_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot_poll).count();
      } else {
        const int64_t ahead = static_cast<int64_t>(cell.period - index % cell.period);
        next_ns             = static_cast<int64_t>(clock.monotonic_ns) + ahead * slot_ns +
                  std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot_lead).count();
        if (next_ns <= now_ns) {
          // The scheduler is late for that slot, or it stopped.
          next_ns = now_ns + (elapsed > 2 * ahead * slot_ns + 10'000'000LL
                                  ? 1'000'000LL
                                  : std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot_poll).count());
        }
      }
    }
    wake_ns = std::min(wake_ns, next_ns);
  }
  return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(wake_ns));
}

void llc_service_impl::deliver(stream& target, const report& indication) noexcept
{
  const size_t bytes = indication.indication_header.size() + indication.indication_message.size();
  for (report_sink* sink : target.sinks) {
    if (bytes > sink->maximum_report_bytes()) {
      ++counters.nof_oversized_reports;
      continue;
    }
    sink->on_report(indication);
    ++counters.nof_indications;
  }
}

void llc_service_impl::collect(stream&                           target,
                               const cell_state&                 cell,
                               const slot_lower_layers_snapshot& snap) noexcept
{
  ++counters.nof_collections;
  try {
    // The start of the slot on the air, as per O-RAN.WG3.TS.E2SM-LLC, Section 8.3.18, not the start of its decision.
    const uint64_t          utc_ns = slot_start_utc(cell, snap.clock, 0);
    const slot_time_stamp_s stamp  = make_stamp(snap.clock.slot, utc_ns);
    const auto              wants  = [&target](lower_layers_meas_type_e type) {
      return std::find(target.measurements.begin(), target.measurements.end(), type) != target.measurements.end();
    };
    const bool wants_rlc  = wants(lower_layers_meas_type_e::dl_rlc_buffer_status);
    const bool wants_pdcp = wants(lower_layers_meas_type_e::dl_pdcp_buffer_status);
    const bool wants_harq = wants(lower_layers_meas_type_e::dl_harq_statistics);

    std::vector<dl_rlc_ue_ids_item_s>                    rlc;
    std::vector<dl_harq_ue_id_item_s>                    harq;
    std::unordered_map<uint16_t, stream::harq_base>      seen;
    for (unsigned i = 0; i != snap.nof_ues; ++i) {
      const slot_lower_layers_ue& ue = snap.ues[i];
      if (wants_harq) {
        seen[ue.ue_index] = {ue.rnti, ue.dl_harq_acks, ue.dl_harq_nacks, ue.dl_harq_dtxs};
      }
      const auto id = resolve(ue.ue_index, ue.rnti);
      if (not id.has_value()) {
        ++counters.nof_ues_without_id;
        continue;
      }
      if (not target.filter.matches(cell.cfg.cell_index, *id)) {
        continue;
      }

      if (wants_rlc) {
        dl_rlc_ue_ids_item_s item;
        for (unsigned l = 0; l != ue.nof_lcs and ue.first_lc + l < snap.nof_lcs; ++l) {
          const slot_lower_layers_lc& lc = snap.lcs[ue.first_lc + l];
          // The grammar has no logical channel 0, the channel of SRB0.
          if (lc.lcid < 1 or lc.lcid > 32 or item.dl_rlc_ue_bearers_list.size() == maxnoof_ue_bearers) {
            continue;
          }
          if ((lc.flags & slot_lower_layers_lc::flag_pdb_valid) == 0) {
            // A logical channel without a 5QI, which the signalling radio bearers are, has no packet delay budget
            // that its head-of-line packet could violate: its time to live is the largest that the element holds.
            dl_rlc_ue_bearers_item_s bearer;
            bearer.lc_id                   = lc.lcid;
            bearer.dl_rlc_buffer_occupancy = lc.pending_bytes;
            bearer.dl_rlc_hol_time_to_live = max_hol_time_to_live;
            item.dl_rlc_ue_bearers_list.push_back(bearer);
            continue;
          }
          // Age of the head-of-line packet in units of 0.5 ms.
          std::optional<uint64_t> age;
          if (lc.pending_bytes == 0) {
            age = 0;
          } else if ((lc.flags & slot_lower_layers_lc::flag_hol_age_valid) != 0) {
            age = (static_cast<uint64_t>(lc.hol_age_slots) * 2U) >> snap.clock.slot.numerology;
          } else {
            const auto entry = hol.find((static_cast<uint32_t>(ue.ue_index) << 8U) | lc.lcid);
            if (entry != hol.end() and entry->second.valid and entry->second.pending_bytes != 0) {
              age = snap.clock.monotonic_ns > entry->second.hol_toa_ns
                        ? (snap.clock.monotonic_ns - entry->second.hol_toa_ns) / 500'000U
                        : 0;
            }
          }
          if (not age.has_value()) {
            ++counters.nof_unknown_hol;
            age = 0;
          }
          const uint64_t budget = static_cast<uint64_t>(lc.pdb_ms) * 2U;
          const uint64_t ttl    = budget > *age ? budget - *age : 0;
          dl_rlc_ue_bearers_item_s bearer;
          bearer.lc_id                   = lc.lcid;
          bearer.dl_rlc_buffer_occupancy = lc.pending_bytes;
          bearer.dl_rlc_hol_time_to_live = static_cast<uint16_t>(std::min<uint64_t>(ttl, max_hol_time_to_live));
          item.dl_rlc_ue_bearers_list.push_back(bearer);
        }
        if (not item.dl_rlc_ue_bearers_list.empty()) {
          item.ue_id = make_ue_id(cell, *id, ue.rnti);
          rlc.push_back(std::move(item));
        }
      }

      if (wants_harq and target.harq_baselined) {
        // A UE that the stream has not seen was created since its last report: its counters started at zero.
        stream::harq_base base;
        const auto        known = target.harq.find(ue.ue_index);
        if (known != target.harq.end() and known->second.rnti == ue.rnti) {
          base = known->second;
        }
        dl_harq_codeword_item_s codeword;
        codeword.dl_su_ack_count  = static_cast<uint32_t>(ue.dl_harq_acks - base.acks);
        codeword.dl_su_nack_count = static_cast<uint32_t>(ue.dl_harq_nacks - base.nacks);
        codeword.dl_su_dtx_count  = static_cast<uint32_t>(ue.dl_harq_dtxs - base.dtxs);
        if (codeword.dl_su_ack_count != 0 or codeword.dl_su_nack_count != 0 or codeword.dl_su_dtx_count != 0) {
          dl_harq_ue_id_item_s item;
          item.harq_ue_id = make_ue_id(cell, *id, ue.rnti);
          item.dl_harq_codeword_list.push_back(codeword);
          harq.push_back(std::move(item));
        }
      }
    }
    if (wants_harq) {
      // The counts of the next report start here, also for the UEs that this one left out.
      target.harq           = std::move(seen);
      target.harq_baselined = true;
    }

    std::optional<slot_time_stamp_s> now_stamp;
    if (wants(lower_layers_meas_type_e::slot_time_stamp)) {
      // The slot at the time the message is sent, as per O-RAN.WG3.TS.E2SM-LLC, Section 8.2.1.4.2.
      slot_clock_reading clock;
      if (cell.control->read_clock(clock) and clock.slot.valid()) {
        now_stamp = make_stamp(clock.slot, slot_start_utc(cell, clock, 0));
      } else {
        now_stamp = stamp;
      }
    }
    std::vector<dl_pdcp_ue_ids_item_s> pdcp_status;
    if (wants_pdcp) {
      collect_pdcp(target, cell, snap, pdcp_status);
    }
    if (rlc.empty() and pdcp_status.empty() and harq.empty() and not now_stamp.has_value()) {
      return;
    }
    send_measurements(target, snap, stamp, utc_ns, rlc, pdcp_status, harq, now_stamp);
  } catch (...) {
    ++counters.nof_encode_failures;
  }
}

void llc_service_impl::send_measurements(stream&                                 target,
                                         const slot_lower_layers_snapshot&       snap,
                                         const slot_time_stamp_s&                stamp,
                                         uint64_t                                utc_ns,
                                         span<const dl_rlc_ue_ids_item_s>        rlc,
                                         span<const dl_pdcp_ue_ids_item_s>       pdcp_status,
                                         span<const dl_harq_ue_id_item_s>        harq,
                                         const std::optional<slot_time_stamp_s>& now_stamp) noexcept
{
  try {
    e2sm_llc_ind_msg_s message;
    auto&              items = message.ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format2_s>().lower_layers_meas_list;
    // The measurements follow the order of the action definition.
    for (const auto type : target.measurements) {
      if (type == lower_layers_meas_type_e::dl_rlc_buffer_status and not rlc.empty()) {
        dl_rlc_buffer_status_s status;
        status.dl_rlc_ue_ids_list.assign(rlc.begin(), rlc.end());
        items.push_back({stamp, std::move(status)});
      } else if (type == lower_layers_meas_type_e::dl_pdcp_buffer_status and not pdcp_status.empty()) {
        dl_pdcp_buffer_status_s status;
        status.dl_pdcp_ue_ids_list.assign(pdcp_status.begin(), pdcp_status.end());
        items.push_back({stamp, std::move(status)});
      } else if (type == lower_layers_meas_type_e::dl_harq_statistics and not harq.empty()) {
        dl_harq_statistics_s statistics;
        statistics.dl_harq_ue_id_list.assign(harq.begin(), harq.end());
        items.push_back({stamp, std::move(statistics)});
      } else if (type == lower_layers_meas_type_e::slot_time_stamp and now_stamp.has_value()) {
        items.push_back({*now_stamp, slot_time_stamp_meas_s{}});
      }
    }
    if (items.empty()) {
      return;
    }
    std::vector<uint8_t> message_octets;
    std::vector<uint8_t> header_octets;
    if (not pack_octets(message_octets, message) or not pack_octets(header_octets, e2sm_llc_ind_hdr_s{})) {
      ++counters.nof_encode_failures;
      return;
    }
    if (message_octets.size() > config.maximum_indication_bytes and
        (rlc.size() > 1 or pdcp_status.size() > 1 or harq.size() > 1)) {
      // The report goes out as two indications of half the UEs each; the slot time stamp travels with the second.
      const size_t rlc_half  = rlc.size() / 2;
      const size_t pdcp_half = pdcp_status.size() / 2;
      const size_t harq_half = harq.size() / 2;
      send_measurements(target,
                        snap,
                        stamp,
                        utc_ns,
                        rlc.first(rlc_half),
                        pdcp_status.first(pdcp_half),
                        harq.first(harq_half),
                        std::nullopt);
      send_measurements(target,
                        snap,
                        stamp,
                        utc_ns,
                        rlc.last(rlc.size() - rlc_half),
                        pdcp_status.last(pdcp_status.size() - pdcp_half),
                        harq.last(harq.size() - harq_half),
                        now_stamp);
      return;
    }
    report indication;
    indication.style              = report_style::measurements;
    indication.indication_header  = header_octets;
    indication.indication_message = message_octets;
    indication.cell_index         = target.cell;
    indication.slot               = snap.clock.slot;
    indication.utc_ns             = utc_ns;
    deliver(target, indication);
  } catch (...) {
    ++counters.nof_encode_failures;
  }
}

std::pair<slot_time, uint64_t>
llc_service_impl::place_slot(cell_state& cell, uint16_t sfn, uint16_t slot_in_frame, uint8_t numerology) noexcept
{
  if (cell.control == nullptr) {
    cell.control = config.slot_control->cell(cell.cfg.cell_index);
  }
  // The occurrence of the slot closest to the slot that the scheduler is deciding.
  slot_time slot;
  slot.sfn                  = sfn;
  slot.slot                 = slot_in_frame;
  slot.numerology           = numerology;
  uint64_t           utc_ns = 0;
  slot_clock_reading clock;
  if (cell.control != nullptr and cell.control->read_clock(clock) and clock.slot.valid() and
      clock.slot.numerology == numerology) {
    const int64_t per_frame = slots_per_frame(numerology);
    const int64_t cycle     = 1024 * per_frame;
    int64_t       distance  = (static_cast<int64_t>(sfn) * per_frame + slot_in_frame) -
                       (static_cast<int64_t>(clock.slot.sfn) * per_frame + clock.slot.slot);
    if (distance > cycle / 2) {
      distance -= cycle;
    } else if (distance < -cycle / 2) {
      distance += cycle;
    }
    const int64_t all   = 1024 * cycle;
    const int64_t index = ((static_cast<int64_t>(slot_index(clock.slot)) + distance) % all + all) % all;
    slot.hyper_sfn      = static_cast<uint16_t>(index / cycle);
    cell.boundaries.observe(clock);
    utc_ns = slot_start_utc(cell, clock, distance);
  }
  return {slot, utc_ns};
}

uint64_t llc_service_impl::slot_start_utc(const cell_state&         cell,
                                          const slot_clock_reading& clock,
                                          int64_t                   distance) const noexcept
{
  const uint8_t numerology = clock.slot.numerology;
  int64_t       start      = 0;
  if (clock.timing_source == slot_timing_source::host_clock_gps_epoch) {
    // The slot grid is on the wall clock of the host: the start follows from the slot index alone.
    const int64_t host_offset =
        std::chrono::duration_cast<std::chrono::nanoseconds>(config.host_clock_utc_offset).count();
    const int64_t cycle = 1024LL * 1024LL * slots_per_frame(numerology);
    const int64_t index = ((static_cast<int64_t>(slot_index(clock.slot)) + distance) % cycle + cycle) % cycle;
    const int64_t near  = static_cast<int64_t>(utc_of(clock.monotonic_ns)) + host_offset;
    start =
        gps_grid_slot_start_ns(static_cast<uint64_t>(index), numerology, near, cell.cfg.gps_epoch_offset) - host_offset;
  } else {
    // The radio sets the slot grid: its estimate, ahead of the decisions by the processing delay.
    const std::optional<int64_t> monotonic =
        cell.boundaries.start_ns(static_cast<int64_t>(clock.slot_count) + distance, cell.cfg.processing_delay_slots);
    const int64_t at = monotonic.has_value()
                           ? *monotonic
                           : static_cast<int64_t>(clock.monotonic_ns) + distance * slot_duration_ns(numerology);
    start            = at + utc_offset_ns;
  }
  return start > 0 ? static_cast<uint64_t>(start) : 0;
}

void llc_service_impl::process_srs(std::unique_lock<std::mutex>& lock) noexcept
{
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  while (not srs_queue.empty() and area != nullptr) {
    const queued_srs queued = srs_queue.front();
    srs_queue.pop_front();
    const seams::srs_raw_record& record = queued.record;
    const auto discard = [area, &record]() { area->discard(record.bulk_slot, record.bulk_generation); };

    cell_state* cell =
        queued.header.cell < MAX_NOF_DU_CELLS ? find_cell(to_du_cell_index(queued.header.cell)) : nullptr;
    if (cell == nullptr or queued.header.numerology > 3) {
      discard();
      continue;
    }
    // The UE of the RNTI, and its identifier.
    std::optional<uint64_t> id;
    auto                    ue = rnti_ues.find((static_cast<uint32_t>(queued.header.cell) << 16U) | queued.header.rnti);
    if (ue != rnti_ues.end()) {
      id = resolve(ue->second, queued.header.rnti);
    }
    if (not id.has_value()) {
      ++counters.nof_srs_without_ue;
      discard();
      continue;
    }
    const auto wanted = [this, cell, &id]() {
      for (const auto& item : streams) {
        if (item->style == report_style::information_copy and item->info_type == lower_layers_info_type_e::srs and
            item->cell == cell->cfg.cell_index) {
          for (const auto& condition : item->conditions) {
            if (condition.filter.matches(cell->cfg.cell_index, *id)) {
              return true;
            }
          }
        }
      }
      return false;
    };
    if (not wanted()) {
      discard();
      continue;
    }
    const auto [slot, utc_ns] = place_slot(*cell, queued.header.sfn, queued.header.slot, queued.header.numerology);

    // The copy is read and packed without the mutex: the drain worker queues further records meanwhile.
    std::vector<uint8_t> message_octets;
    bool                 packed = false;
    bool                 opened = false;
    lock.unlock();
    try {
      const span<const uint8_t> res = area->open(record.bulk_slot, record.bulk_generation, record.bulk_bytes);
      opened                        = not res.empty();
      if (opened) {
        e2sm_llc_ind_msg_s message;
        auto&              format1 = message.ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format1_s>();
        format1.slot_time_stamp    = make_stamp(slot, utc_ns);
        auto&      copy            = format1.lower_layers_info_type.emplace<srs_s>();
        const bool built           = build_srs_copy(copy, record, res, config.srs_copy);
        area->close(record.bulk_slot, record.bulk_generation);
        packed = built and pack_octets(message_octets, message);
      }
    } catch (...) {
      packed = false;
    }
    lock.lock();
    if (not opened) {
      ++counters.nof_expired_srs;
      continue;
    }
    if (not packed) {
      ++counters.nof_encode_failures;
      continue;
    }

    bool sent = false;
    for (auto& item : streams) {
      if (item->style != report_style::information_copy or item->info_type != lower_layers_info_type_e::srs or
          item->cell != cell->cfg.cell_index) {
        continue;
      }
      // The copy goes under the first condition that its UE satisfies. The SRS information element names no UE: the
      // condition identifier of the header is what attributes the copy.
      const trigger_condition* condition = nullptr;
      for (const auto& candidate : item->conditions) {
        if (candidate.filter.matches(cell->cfg.cell_index, *id)) {
          condition = &candidate;
          break;
        }
      }
      if (condition == nullptr) {
        continue;
      }
      e2sm_llc_ind_hdr_s header;
      header.ric_event_trigger_condition_id = condition->id;
      std::vector<uint8_t> header_octets;
      try {
        if (not pack_octets(header_octets, header)) {
          ++counters.nof_encode_failures;
          continue;
        }
      } catch (...) {
        ++counters.nof_encode_failures;
        continue;
      }
      report indication;
      indication.style              = report_style::information_copy;
      indication.indication_header  = header_octets;
      indication.indication_message = message_octets;
      indication.cell_index         = cell->cfg.cell_index;
      indication.slot               = slot;
      indication.utc_ns             = utc_ns;
      deliver(*item, indication);
      sent = true;
    }
    if (sent) {
      ++counters.nof_srs_copies;
    }
  }
}

void llc_service_impl::process_csi() noexcept
{
  while (not csi_queue.empty()) {
    // The reports of one cell and slot travel together.
    const seams::seam_record_header first = csi_queue.front().header;
    std::vector<queued_csi>         batch;
    try {
      while (not csi_queue.empty() and csi_queue.front().header.cell == first.cell and
             csi_queue.front().header.sfn == first.sfn and csi_queue.front().header.slot == first.slot) {
        batch.push_back(csi_queue.front());
        csi_queue.pop_front();
      }
    } catch (...) {
      ++counters.nof_encode_failures;
      csi_queue.pop_front();
      continue;
    }
    cell_state* cell = first.cell < MAX_NOF_DU_CELLS ? find_cell(to_du_cell_index(first.cell)) : nullptr;
    if (cell == nullptr or first.numerology > 3) {
      continue;
    }
    // The slot of the UCI, placed on the timeline by the slot clock of the cell.
    const auto [slot, utc_ns]     = place_slot(*cell, first.sfn, first.slot, first.numerology);
    const slot_time_stamp_s stamp = make_stamp(slot, utc_ns);

    for (auto& item : streams) {
      if (item->style != report_style::information_copy or item->cell != cell->cfg.cell_index) {
        continue;
      }
      try {
        // A report is copied under the first condition that its UE satisfies.
        std::vector<std::pair<const trigger_condition*, uint64_t>> assigned(batch.size(), {nullptr, 0});
        for (size_t i = 0; i != batch.size(); ++i) {
          const auto id = resolve(batch[i].record.du_ue_index, batch[i].record.rnti);
          if (not id.has_value()) {
            ++counters.nof_ues_without_id;
            continue;
          }
          for (const auto& candidate : item->conditions) {
            if (candidate.filter.matches(cell->cfg.cell_index, *id)) {
              assigned[i] = {&candidate, *id};
              break;
            }
          }
        }
        // One indication per condition of the trigger that a report of the batch satisfies.
        for (const auto& condition : item->conditions) {
          csi_s copies;
          for (size_t i = 0; i != batch.size(); ++i) {
            if (assigned[i].first != &condition) {
              continue;
            }
            const auto&      record = batch[i].record;
            csi_ue_id_item_s ue;
            ue.ue_id           = make_ue_id(*cell, assigned[i].second, record.rnti);
            ue.ch_carrying_uci = record.channel == seams::uci_csi_raw_record::channel_pusch
                                     ? csi_ue_id_item_s::ch_carrying_uci_e::pusch
                                     : csi_ue_id_item_s::ch_carrying_uci_e::pucch;
            csi_report_item_s copy;
            copy.csi_report_cfg_id = record.report_cfg_id;
            const auto take        = [](bit_string_s& out, const uint8_t* bytes, uint16_t nof_bits) {
              out.nof_bits = std::min<uint32_t>(nof_bits, seams::uci_csi_raw_max_part_bytes * 8U);
              out.octets.assign(bytes, bytes + (out.nof_bits + 7) / 8);
            };
            take(copy.csi_fields_csi_report_part1, record.part1, record.part1_nof_bits);
            if ((record.flags & seams::uci_csi_raw_record::flag_part2_present) != 0) {
              take(copy.csi_fields_csi_report_part2.emplace(), record.part2, record.part2_nof_bits);
            }
            ue.csi_report_list.push_back(std::move(copy));
            copies.csi_ue_id_list.push_back(std::move(ue));
          }
          if (copies.csi_ue_id_list.empty()) {
            continue;
          }
          e2sm_llc_ind_msg_s message;
          auto&              format1 = message.ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format1_s>();
          format1.slot_time_stamp    = stamp;
          format1.lower_layers_info_type = std::move(copies);
          e2sm_llc_ind_hdr_s header;
          header.ric_event_trigger_condition_id = condition.id;
          std::vector<uint8_t> message_octets;
          std::vector<uint8_t> header_octets;
          if (not pack_octets(message_octets, message) or not pack_octets(header_octets, header)) {
            ++counters.nof_encode_failures;
            continue;
          }
          report indication;
          indication.style              = report_style::information_copy;
          indication.indication_header  = header_octets;
          indication.indication_message = message_octets;
          indication.cell_index         = cell->cfg.cell_index;
          indication.slot               = slot;
          indication.utc_ns             = utc_ns;
          deliver(*item, indication);
        }
      } catch (...) {
        ++counters.nof_encode_failures;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

llc_service_impl::llc_service_impl(service_config config_) : config(std::move(config_)), control(config)
{
  for (const auto& cfg : config.cells) {
    cell_state cell;
    cell.cfg = cfg;
    cell.cgi.set(asn1::e2sm::cgi_c::types::nr_cgi);
    cell.cgi.nr_cgi().plmn_id.from_number((static_cast<uint32_t>(cfg.plmn[0]) << 16U) |
                                          (static_cast<uint32_t>(cfg.plmn[1]) << 8U) | cfg.plmn[2]);
    cell.cgi.nr_cgi().nr_cell_id.from_number(cfg.nci);
    cells.push_back(std::move(cell));
  }
  snapshot              = std::make_unique<slot_lower_layers_snapshot>();
  csi_seam_tap.owner      = this;
  srs_seam_tap.owner         = this;
  ue_identity_seam_tap.owner = this;
  // [Implementation-defined] UEs come and go at signalling rate.
  ue_identity_seam_tap.tolerated_delay = std::chrono::milliseconds(100);
  if (offers_srs()) {
    const seams::seam_id ids[] = {seams::seam_id::ue_identity};
    config.seams->add_tap(ue_identity_seam_tap, ids);
  }
  rlc_seam_tap.owner      = this;
  pdcp_seam_tap.owner     = this;
  identity_seam_tap.owner = this;
  // [Implementation-defined] The bearers change at signalling rate; while only they are followed, the drain worker
  // need not wake up every poll period.
  identity_seam_tap.tolerated_delay = std::chrono::milliseconds(100);
  if (offers_pdcp()) {
    const seams::seam_id ids[] = {seams::seam_id::bearer_identity};
    config.seams->add_tap(identity_seam_tap, ids);
  }

  // The function definition lists the styles whose sources the core has, and no other.
  e2sm_llc_ran_function_definition_s def;
  def.ran_function_name.ran_function_short_name.from_string(ran_function_short_name);
  def.ran_function_name.ran_function_e2sm_o_id.from_string(ran_function_oid);
  def.ran_function_name.ran_function_description.from_string(ran_function_description);
  if (offers(report_style::information_copy)) {
    def.ric_event_trigger_style_list.push_back({1, {}, 1});
    def.ric_event_trigger_style_list.back().ric_event_trigger_style_name.from_string("Lower Layers Information Event");
    def.ric_report_style_list.push_back({1, {}, 1, 1, 1, 1});
    def.ric_report_style_list.back().ric_report_style_name.from_string("Lower Layers Information Copy");
  }
  if (offers(report_style::measurements)) {
    def.ric_event_trigger_style_list.push_back({2, {}, 2});
    def.ric_event_trigger_style_list.back().ric_event_trigger_style_name.from_string("Periodic");
    def.ric_report_style_list.push_back({2, {}, 2, 2, 1, 2});
    def.ric_report_style_list.back().ric_report_style_name.from_string("Lower Layers Measurements");
  }
  if (not pack_octets(definition, def)) {
    definition.clear();
  }
  // The CONTROL styles that the executor serves, for the adapters that accept controls.
  if (offers(control_style::logical_channel_handling)) {
    def.ric_ctrl_style_list.emplace_back();
    ran_function_definition_ctrl_item_s& style = def.ric_ctrl_style_list.back();
    style.ric_ctrl_style_type                  = static_cast<int64_t>(control_style::logical_channel_handling);
    style.ric_ctrl_style_name.from_string("Logical Channels Handling Control");
    style.ric_ctrl_action_list.emplace_back();
    style.ric_ctrl_action_list.back().ric_ctrl_action_id = 1;
    style.ric_ctrl_action_list.back().ric_ctrl_action_name.from_string("DL Logical Channels Handling Control");
    style.ric_ctrl_hdr_format_type     = 1;
    style.ric_ctrl_msg_format_type     = 1;
    style.ric_ctrl_outcome_format_type = 1;
  }
  if (offers(control_style::scheduling_parameters)) {
    def.ric_ctrl_style_list.emplace_back();
    ran_function_definition_ctrl_item_s& style = def.ric_ctrl_style_list.back();
    style.ric_ctrl_style_type                  = static_cast<int64_t>(control_style::scheduling_parameters);
    style.ric_ctrl_style_name.from_string("Scheduling Parameters Control");
    style.ric_ctrl_action_list.emplace_back();
    style.ric_ctrl_action_list.back().ric_ctrl_action_id = 1;
    style.ric_ctrl_action_list.back().ric_ctrl_action_name.from_string("DL Scheduling Parameters Control");
    style.ric_ctrl_hdr_format_type     = 1;
    style.ric_ctrl_msg_format_type     = 1;
    style.ric_ctrl_outcome_format_type = 1;
  }
  if (def.ric_ctrl_style_list.empty() or not pack_octets(definition_with_control, def)) {
    definition_with_control = definition;
  }
  worker = std::thread([this]() { worker_loop(); });
}

llc_service_impl::~llc_service_impl()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
  }
  wake.notify_all();
  if (worker.joinable()) {
    worker.join();
  }
  // Subscriptions do not outlive the core. What they would have released is released here.
  if (config.seams != nullptr) {
    if (csi_users != 0) {
      config.seams->remove_tap(csi_seam_tap);
    }
    if (srs_users != 0) {
      config.seams->remove_tap(srs_seam_tap);
    }
    if (offers_srs()) {
      config.seams->remove_tap(ue_identity_seam_tap);
    }
    if (rlc_users != 0) {
      config.seams->remove_tap(rlc_seam_tap);
    }
    if (pdcp_users != 0) {
      config.seams->remove_tap(pdcp_seam_tap);
    }
    if (offers_pdcp()) {
      config.seams->remove_tap(identity_seam_tap);
    }
  }
  for (auto& cell : cells) {
    if (cell.control != nullptr and cell.period != 0) {
      cell.control->set_lower_layers_snapshot_period(0);
    }
  }
}

} // namespace

std::shared_ptr<llc_service> ocudu::llc::create_llc_service(service_config config)
{
  return std::make_shared<llc_service_impl>(std::move(config));
}

std::array<uint8_t, 8> ocudu::llc::to_ntp_timestamp(uint64_t utc_ns) noexcept
{
  // Seconds between 1900-01-01, the prime epoch of NTP, and 1970-01-01.
  constexpr uint64_t ntp_unix_offset_s = 2208988800ULL;
  const uint64_t     seconds          = utc_ns / 1'000'000'000ULL + ntp_unix_offset_s;
  // The fraction counts units of 2^-32 s.
  const uint64_t         fraction = ((utc_ns % 1'000'000'000ULL) << 32U) / 1'000'000'000ULL;
  std::array<uint8_t, 8> out{};
  for (unsigned i = 0; i != 4; ++i) {
    out[i]     = static_cast<uint8_t>(seconds >> (24U - 8U * i));
    out[4 + i] = static_cast<uint8_t>(fraction >> (24U - 8U * i));
  }
  return out;
}
