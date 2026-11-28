// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ran_functions/isac_function.h"
#include "ran_functions/management_function.h"
#include "ran_functions/ran_events_function.h"
#include "ran_functions/rc_function.h"
#include "ran_functions/spectrum_function.h"
#include "ran_functions/telemetry_function.h"
#include "ocudu/dapp/e3/aper_codec.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/dapp/e3/zmq_association_server.h"
#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/function_counters.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <unordered_map>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

int64_t realtime_ns() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

uint64_t monotonic_ns() noexcept
{
  const auto value =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return value > 0 ? static_cast<uint64_t>(value) : 1;
}

/// Partially reassembled inbound control action (fragments share the PDU id).
struct control_assembly {
  uint32_t pdu_id{};
  uint16_t ran_function{};
  uint16_t control_id{};
  uint32_t fragment_count{};
  uint32_t next_index{};
  uint32_t payload_bytes{};
  /// The control's first fragment asked for an E3-ControlResponse.
  bool request_ack{};
  /// Target slot and validity of the control, read from its first fragment.
  std::optional<e3ap_time_target> target_time;
  std::optional<uint32_t>         validity_slots;
  uint64_t                        started_ns{};
  std::vector<uint8_t>            bytes;
};

struct subscription_state {
  uint16_t subscription_id{};
  uint16_t ran_function{};
  /// Controls of the function that the dApp named in its request.
  std::vector<uint16_t> control_ids;
  /// The request as admitted, kept to recognise a repeat and to modify in place.
  e3ap_subscription_request request;
  /// Hash of what makes two requests the same subscription (\ref request_key).
  uint64_t request_key{};
  /// Distinguishes what a function holds for a subscription from what it held before a modification.
  uint8_t generation{};
  /// Protocol lifetime, independent of the renewable portable-store lease.
  std::optional<std::chrono::steady_clock::time_point> expires_at;
  /// Regions whose rows the indications of the subscription name.
  std::vector<std::shared_ptr<e3_shared_region>> regions;
  std::unique_ptr<e3_subscription>               handle;
  /// Number of the last indication of each telemetry of the subscription, by telemetry identifier.
  std::vector<std::pair<uint16_t, uint64_t>> sequences;
  /// Indications sent and dropped, in the counters of the RAN functions of the node.
  std::shared_ptr<ocudu::ran_functions::subscription_counter> counter;

  /// Returns the number of the next indication of a telemetry. A number is used once, whether the indication leaves
  /// or not, so that the dApp sees a gap for every indication that it did not get.
  uint64_t take_sequence(uint16_t telemetry_id)
  {
    for (auto& item : sequences) {
      if (item.first == telemetry_id) {
        return ++item.second;
      }
    }
    sequences.emplace_back(telemetry_id, 1);
    return 1;
  }
};

/// Encoding a peer speaks, fixed by its setup request.
enum class wire_format : uint8_t { aper, protobuf };

codec_result<e3ap_pdu> decode_as(wire_format wire, ocudu::span<const uint8_t> message) noexcept
{
  switch (wire) {
    case wire_format::aper:
      return e3ap_asn1_codec::decode(message);
    case wire_format::protobuf:
      return e3ap_protobuf_codec::decode(message);
  }
  return {std::nullopt, "unknown wire format"};
}

codec_result<std::vector<uint8_t>> encode_as(wire_format wire, const e3ap_pdu& pdu) noexcept
{
  switch (wire) {
    case wire_format::aper:
      return e3ap_asn1_codec::encode(pdu);
    case wire_format::protobuf:
      return e3ap_protobuf_codec::encode(pdu);
  }
  return {std::nullopt, "unknown wire format"};
}

/// FNV-1a over the fields that make two subscription requests the same subscription: the function,
/// both identifier lists, the service-model parameters, the delivery and the interval. The
/// duration is left out: asking again for a subscription one already holds does not make another.
uint64_t request_key(const e3ap_subscription_request& request) noexcept
{
  uint64_t   hash = 14695981039346656037ULL;
  const auto mix  = [&hash](uint64_t value, unsigned bytes) {
    for (unsigned index = 0; index != bytes; ++index) {
      hash ^= (value >> (8 * index)) & 0xffU;
      hash *= 1099511628211ULL;
    }
  };
  mix(request.ran_function_identifier, 2);
  mix(request.telemetry_identifiers.size(), 2);
  for (const uint16_t id : request.telemetry_identifiers) {
    mix(id, 2);
  }
  mix(request.control_identifiers.size(), 2);
  for (const uint16_t id : request.control_identifiers) {
    mix(id, 2);
  }
  mix(request.subscription_data.size(), 4);
  for (const uint8_t byte : request.subscription_data) {
    mix(byte, 1);
  }
  mix(request.delivery_mode ? 1U + static_cast<uint8_t>(*request.delivery_mode) : 0U, 1);
  mix(request.minimum_by_reference_bytes ? 1ULL + *request.minimum_by_reference_bytes : 0ULL, 5);
  mix(request.periodicity ? 1ULL + static_cast<uint64_t>(request.periodicity->count()) : 0ULL, 8);
  if (request.time_alignment) {
    mix(request.time_alignment->every_n_slots, 2);
    mix(request.time_alignment->phase, 2);
    mix(request.time_alignment->cell ? 1U + *request.time_alignment->cell : 0U, 3);
  }
  return hash;
}

/// Features of the shared grammar this agent always implements; a setup grants those of them the
/// dApp asked for. The agent adds radioTime when it was given a slot control plane, and dataChannel
/// and byReference when it serves a data channel.
constexpr e3ap_capabilities base_capabilities{e3ap_capability::fragmentation,
                                              e3ap_capability::subscription_modification};

/// [Implementation-defined] Interval at which the timer of the agent applies the timeouts of the data channel.
constexpr uint64_t data_channel_timeout_check_ns = 50'000'000;

/// Memory of the shared regions of an agent. The regions refer to it, so it outlives the agent when a region does.
struct region_account {
  std::atomic<uint64_t> bytes{0};
  std::atomic<uint32_t> regions{0};
};

struct dapp_session {
  uint64_t    association_id{};
  uint64_t    opened_ns{};
  std::string peer_address;
  /// Identity that the transport proved.
  ocudu::ran_functions::peer_identity identity;
  /// Identity as text, under which the dApp may take up its parked identifiers or supersede its live association.
  std::string identity_key;
  /// Authority of the dApp, resolved at setup.
  std::optional<ocudu::ran_functions::authority_grant> grant;
  /// Identity and role as the audit log states them, made once.
  std::array<char, ocudu::ran_functions::audit_record::text_length + 1> audit_peer{};
  /// Counters of the identity of the dApp in the management inventory, moved by its audit records.
  std::shared_ptr<ocudu::ran_functions::peer_counter> counters;
  bool                                                setup_done{};
  /// The peer stamped its setup request, so it decodes the timestamp field;
  /// a peer built against the pre-timestamp module cannot, and gets none.
  bool peer_timestamps{};
  /// Encoding (fixed at setup).
  wire_format wire{wire_format::aper};
  /// Capabilities granted at setup. Absent: the peer stated none and is sent only what libe3's own
  /// grammar carries.
  std::optional<e3ap_capabilities> capabilities;
  /// Identity the dApp presented, under which its identifiers are kept if it vanishes.
  std::optional<management::identifier> dapp_instance;
  /// Subscription identifiers this dApp held before it vanished, by \ref request_key, for its
  /// repeated requests to take up again.
  std::vector<std::pair<uint64_t, uint16_t>> restorable;
  /// The dApp released, or the RAN told it so: nothing is kept for a return.
  bool released{};
  /// A setup request selected \ref wire.
  bool wire_bound{};

  bool grants(e3ap_capability capability) const noexcept { return capabilities && capabilities->has(capability); }
  bool shared_grammar() const noexcept { return capabilities.has_value(); }

  uint16_t    dapp_id{};
  std::string dapp_name;
  uint32_t    next_pdu_id{1};
  /// ZMQ carrier: every session's PDUs share one PUB stream and a response names its request only, so ids
  /// come from one server-wide counter there and never repeat across sessions.
  std::atomic<uint32_t>*                 shared_pdu_ids{};
  uint16_t                               next_subscription_id{1};
  std::map<uint16_t, subscription_state> subscriptions;
  /// A region that the dApp was sent, with the number of its subscriptions that use it.
  struct held_region {
    std::shared_ptr<e3_shared_region> region;
    unsigned                          uses{};
  };
  std::vector<held_region>        regions;
  std::optional<control_assembly> control;
  uint64_t                        control_requests{};
  /// A control in fragments that was refused before its last fragment arrived.
  struct refused_control {
    uint32_t pdu_id{};
    uint64_t refused_ns{};
  };
  /// The last such control. Its remaining fragments are dropped without an answer: a control is answered once.
  std::optional<refused_control> refused;

  /// An xApp control sent with requestAck whose E3-ControlResponse is due.
  struct awaited_answer {
    /// E3-PDU identifier the control left with, which the answer names as its requestId.
    uint32_t pdu_id{};
    uint32_t sequence_identifier{};
    uint64_t token{};
    /// RAN function the control named, which its answer names too.
    uint16_t ran_function{};
  };
  /// Answers the dApp owes, oldest first. In the session, so that taking one allocates nothing.
  std::array<awaited_answer, e3ap_maximum_awaited_xapp_answers> awaited_answers{};
  std::size_t                                                   nof_awaited_answers{};

  uint32_t take_pdu_id() noexcept
  {
    if (shared_pdu_ids != nullptr) {
      uint32_t id = shared_pdu_ids->fetch_add(1, std::memory_order_relaxed);
      // wrapped: 0 is not a valid E3-MessageID
      if (id == 0) {
        id = shared_pdu_ids->fetch_add(1, std::memory_order_relaxed);
      }
      return id;
    }
    const uint32_t id = next_pdu_id;
    next_pdu_id       = next_pdu_id == e3ap_asn1_codec::maximum_message_id ? 1 : next_pdu_id + 1;
    return id;
  }

  /// Encodes in the encoding the peer speaks.
  codec_result<std::vector<uint8_t>> encode(const e3ap_pdu& pdu) const noexcept { return encode_as(wire, pdu); }
};

/// Any E3AP 1.x: the version text says which document a peer was built from, and features are
/// negotiated by capabilities, so a minor or patch difference is never a reason to refuse.
bool protocol_version_supported(const std::string& version) noexcept
{
  return version == "1" || version.rfind("1.", 0) == 0;
}

/// Bounds a refusal's text to E3-Text: an over-long detail would fail the size constraint inside
/// the encoder and suppress the very reply an integrator relies on.
std::string bounded_detail(std::string detail)
{
  if (detail.size() > e3ap_asn1_codec::maximum_text_bytes) {
    detail.resize(e3ap_asn1_codec::maximum_text_bytes);
  }
  return detail;
}

} // namespace

uint32_t ocudu::dapp::e3::telemetry_queue_depth(uint16_t telemetry_id, uint32_t large_object_depth) noexcept
{
  switch (telemetry_id) {
    case telemetry_id_pusch_crc:
      // One byte per object, but every transport block publishes: sixteen
      // chunks absorb multi-UE grant bursts between 5 ms drains.
      return 16;
    case telemetry_id_srs_channel:
    case telemetry_id_pusch_dmrs_channel:
      // Coefficient vectors are a few KiB; eight objects cover several UEs.
      return 8;
    case telemetry_id_gnb_metrics_json:
      // Reports are tens of KiB and periodic; two whole reports of up to 256 KiB.
      return 8;
    default:
      return std::max<uint32_t>(1, large_object_depth);
  }
}

struct e3ap_sctp_server::implementation {
  implementation(e3ap_sctp_server_config config_, std::shared_ptr<e3_connection_registry> connections_) :
    config(std::move(config_)), connections(std::move(connections_))
  {
    if (connections) {
      // The inventory states the counters of the RAN functions of the process, those of the E2 agents included.
      connections->set_function_counters_source(&function_counter_records);
      connections->set_peer_counters_source(&peer_counter_records);
    }
  }

  ~implementation()
  {
    if (connections) {
      connections->set_function_counters_source({});
      connections->set_peer_counters_source({});
    }
  }

  /// Returns the counters of the RAN functions of the process as the management inventory states them.
  static std::vector<ran_function_counter_record> function_counter_records()
  {
    std::vector<ran_function_counter_record> rows;
    for (const ocudu::ran_functions::counter_record& row :
         ocudu::ran_functions::function_counter_table::instance().snapshot()) {
      ran_function_counter_record out;
      out.interface           = static_cast<uint8_t>(row.key.interface);
      out.ran_function_id     = row.key.ran_function_id;
      out.peer                = row.key.peer;
      out.subscription_id     = row.key.subscription;
      out.indications_sent    = row.indications_sent;
      out.indications_dropped = row.indications_dropped;
      out.controls_executed   = row.controls_executed;
      out.controls_refused    = row.controls_refused;
      if (row.last_applied_slot.has_value()) {
        const slot_time& slot = *row.last_applied_slot;
        out.last_applied_slot =
            applied_slot_record{slot.hyper_sfn, slot.sfn, slot.slot, static_cast<uint16_t>(10U << slot.numerology)};
      }
      rows.push_back(out);
    }
    return rows;
  }

  /// Returns the counters of the peers of the process as the management inventory states them.
  static std::vector<ran_peer_counter_record> peer_counter_records()
  {
    using ocudu::ran_functions::audit_refusal;
    std::vector<ran_peer_counter_record> rows;
    for (const ocudu::ran_functions::peer_counter_record& row :
         ocudu::ran_functions::function_counter_table::instance().peer_snapshot()) {
      ran_peer_counter_record out;
      out.interface = static_cast<uint8_t>(row.interface);
      out.identity  = row.identity;
      if (row.interface == ocudu::ran_functions::counted_interface::e3 && row.peer_id != 0 && row.peer_id <= 65535) {
        out.dapp_id = static_cast<uint16_t>(row.peer_id);
      }
      out.association_id         = row.association;
      out.associations_up        = row.associations_up;
      out.associations_down      = row.associations_down;
      out.associations_refused   = row.associations_refused;
      out.refused_no_role        = row.refused(audit_refusal::no_role);
      out.refused_function       = row.refused(audit_refusal::function_not_granted);
      out.refused_telemetry      = row.refused(audit_refusal::telemetry_not_granted);
      out.refused_control        = row.refused(audit_refusal::control_not_granted);
      out.refused_authentication = row.refused(audit_refusal::authentication);
      out.refused_data_channel   = row.refused(audit_refusal::data_channel);
      out.refused_other          = row.refused(audit_refusal::other);
      out.controls_admitted      = row.controls_admitted;
      out.controls_refused       = row.controls_refused;
      if (row.last_refusal_utc_ns != 0) {
        out.last_refusal_utc_ns = row.last_refusal_utc_ns;
      }
      rows.push_back(std::move(out));
    }
    return rows;
  }

  // ------------------------------------------------------------------------
  // Helpers
  // ------------------------------------------------------------------------

  dapp_session* session_of(sctp_association& association) noexcept
  {
    return static_cast<dapp_session*>(association.context());
  }

  struct pending_xapp_control {
    uint16_t                dapp_identifier{};
    uint16_t                ran_function_identifier{};
    std::vector<uint8_t>    data;
    uint64_t                association_id{};
    std::optional<uint32_t> sequence_identifier;
    bool                    request_ack{};
    uint64_t                token{};
  };
  static constexpr std::size_t maximum_pending_xapp_controls = 64;
  /// Sequence ids the server assigns to xApp controls that arrive without one (never 0).
  uint32_t                     next_sequence_identifier{1};
  static constexpr std::size_t maximum_recent_reports = 16;

  /// Marks an identifier kept for a vanished dApp (no association holds it).
  static constexpr uint64_t parked_association = UINT64_MAX;

  /// One pool, 1..65535, for every peer. Protected by cross_thread_mutex.
  /// Each identifier is bound to a non-reused transport association, including queued controls.
  std::array<uint64_t, 65536> dapp_associations{};
  /// Identifiers never handed out yet, in ascending order; 0 once all were.
  uint16_t next_fresh_id{1};
  /// Freed identifiers, oldest first, with the time they were freed.
  std::deque<std::pair<uint16_t, std::chrono::steady_clock::time_point>> freed_ids;

  /// Lends shared regions to the RAN functions within the budget of the agent.
  struct region_pool final : e3_region_pool {
    explicit region_pool(const e3ap_sctp_server_config& config_) : config(config_) {}

    std::shared_ptr<e3_shared_region> create_region(uint64_t row_payload_bytes, std::string& detail) noexcept override
    {
      return create_region(row_payload_bytes, 0, detail);
    }

    std::shared_ptr<e3_shared_region>
    create_region(uint64_t row_payload_bytes, uint16_t minimum_rows, std::string& detail) noexcept override
    {
      try {
        const uint16_t nof_rows  = std::max<uint16_t>(config.shared_region_rows, minimum_rows);
        const uint64_t row_bytes = (64ULL + row_payload_bytes + 63) / 64 * 64;
        const uint64_t required  = 64 + row_bytes * nof_rows;
        const uint64_t used      = account->bytes.load(std::memory_order_relaxed);
        if (used > config.maximum_shared_region_bytes || required > config.maximum_shared_region_bytes - used) {
          detail = "shared region admission budget exhausted";
          return nullptr;
        }
        e3_shared_region_config region_config;
        region_config.name              = "e3r-" + std::to_string(++created);
        region_config.row_payload_bytes = row_payload_bytes;
        region_config.nof_rows          = nof_rows;
        region_config.row_retention     = config.shared_region_row_retention;
        auto region                     = e3_shared_region::create(region_config);
        if (!region.first) {
          detail = "cannot create a shared region: " + region.second;
          return nullptr;
        }
        const uint64_t bytes = region.first->size();
        // The deleter holds the account, not the agent: a region may outlive the agent in the hands of a function.
        std::shared_ptr<e3_shared_region> shared(region.first.get(), [held = account, bytes](e3_shared_region* item) {
          held->bytes.fetch_sub(bytes, std::memory_order_relaxed);
          held->regions.fetch_sub(1, std::memory_order_relaxed);
          delete item;
        });
        static_cast<void>(region.first.release());
        account->bytes.fetch_add(bytes, std::memory_order_relaxed);
        account->regions.fetch_add(1, std::memory_order_relaxed);
        return shared;
      } catch (...) {
        detail = "out of memory";
        return nullptr;
      }
    }

    const e3ap_sctp_server_config&  config;
    std::shared_ptr<region_account> account{std::make_shared<region_account>()};
    uint64_t                        created{0};
  };
  region_pool regions{config};
  /// Socket on which dApps of the same host collect the descriptors of their regions. Null when not served.
  std::unique_ptr<e3_data_channel> channel;
  /// Monotonic time at which the timer last applied the timeouts of the data channel.
  uint64_t channel_serviced_ns{0};

  /// \brief Sends a dApp the regions of a subscription that it does not hold yet and counts their use.
  /// \return An empty text, or why the dApp may not hold them.
  std::string hold_regions(dapp_session& session, const std::vector<std::shared_ptr<e3_shared_region>>& wanted)
  {
    const auto held = [&session](const std::shared_ptr<e3_shared_region>& region) {
      return std::find_if(session.regions.begin(), session.regions.end(), [&region](const auto& item) {
        return item.region == region;
      });
    };
    uint64_t    bytes = 0;
    std::size_t count = session.regions.size();
    for (const auto& item : session.regions) {
      bytes += item.region->size();
    }
    for (auto it = wanted.begin(); it != wanted.end(); ++it) {
      if (held(*it) == session.regions.end() && std::find(wanted.begin(), it, *it) == it) {
        bytes += (*it)->size();
        ++count;
      }
    }
    if (count > config.maximum_shared_regions_per_dapp || bytes > config.maximum_shared_region_bytes_per_dapp) {
      return "shared region quota of this dApp exhausted";
    }
    for (std::size_t index = 0; index != wanted.size(); ++index) {
      const auto found = held(wanted[index]);
      if (found != session.regions.end()) {
        ++found->uses;
        continue;
      }
      if (channel == nullptr || !channel->grant(session.association_id, wanted[index])) {
        release_regions(session, {wanted.begin(), wanted.begin() + static_cast<std::ptrdiff_t>(index)});
        return "the data channel of this dApp is not connected";
      }
      session.regions.push_back({wanted[index], 1});
    }
    return {};
  }

  /// Ends the use of regions by a subscription. A region that no subscription of the dApp uses is withdrawn from it.
  void release_regions(dapp_session& session, const std::vector<std::shared_ptr<e3_shared_region>>& used) noexcept
  {
    for (const auto& region : used) {
      const auto found = std::find_if(session.regions.begin(), session.regions.end(), [&region](const auto& item) {
        return item.region == region;
      });
      if (found == session.regions.end()) {
        continue;
      }
      if (--found->uses == 0) {
        if (channel != nullptr) {
          channel->revoke(session.association_id, region->name());
        }
        session.regions.erase(found);
      }
    }
  }

  /// A dApp that vanished without a release, kept for \c restore_grace under its dAppInstance.
  struct parked_dapp {
    uint16_t dapp_id{};
    /// Identity of the dApp: only the same identity takes the identifiers up.
    std::string                                identity_key;
    std::vector<std::pair<uint64_t, uint16_t>> subscriptions;
    std::chrono::steady_clock::time_point      deadline;
  };
  std::map<std::array<uint8_t, 16>, parked_dapp> parked;
  /// Associations whose dApp came back on another one; closed at the next timer tick.
  std::vector<uint64_t> superseded;

  /// A never-used identifier first; then the one freed longest ago, once its quarantine is over.
  /// So an identifier returns to use as late as the pool allows, and a late message of the dApp
  /// that held it finds nobody.
  std::optional<uint16_t> allocate_dapp_id(const dapp_session& session) noexcept
  {
    std::lock_guard<std::mutex> lock(cross_thread_mutex);
    if (next_fresh_id != 0) {
      const uint16_t id     = next_fresh_id;
      next_fresh_id         = id == 65535 ? 0 : id + 1;
      dapp_associations[id] = session.association_id;
      return id;
    }
    if (freed_ids.empty() ||
        std::chrono::steady_clock::now() - freed_ids.front().second < config.identifier_quarantine) {
      return std::nullopt;
    }
    const uint16_t id = freed_ids.front().first;
    freed_ids.pop_front();
    dapp_associations[id] = session.association_id;
    return id;
  }

  void free_dapp_id(uint16_t id) noexcept
  {
    std::lock_guard<std::mutex> lock(cross_thread_mutex);
    dapp_associations[id] = 0;
    freed_ids.emplace_back(id, std::chrono::steady_clock::now());
  }

  void release_dapp_id(const dapp_session& session) noexcept
  {
    {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      if (dapp_associations[session.dapp_id] != session.association_id) {
        return;
      }
    }
    free_dapp_id(session.dapp_id);
  }

  /// Keeps the identifiers of a dApp that vanished without a release, for its return.
  void park(const dapp_session& session)
  {
    parked_dapp record;
    record.dapp_id      = session.dapp_id;
    record.identity_key = session.identity_key;
    record.deadline     = std::chrono::steady_clock::now() + config.restore_grace;
    for (const auto& [id, subscription] : session.subscriptions) {
      record.subscriptions.emplace_back(subscription.request_key, id);
    }
    {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      dapp_associations[session.dapp_id] = parked_association;
    }
    parked[session.dapp_instance->bytes] = std::move(record);
  }

  void expire_parked() noexcept
  {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = parked.begin(); it != parked.end();) {
      if (now >= it->second.deadline) {
        free_dapp_id(it->second.dapp_id);
        it = parked.erase(it);
      } else {
        ++it;
      }
    }
  }

  /// Hands a returning dApp the identifier it had; false when nothing is kept for its instance.
  bool restore_into(dapp_session& session) noexcept
  {
    if (!session.dapp_instance) {
      return false;
    }
    const auto found = parked.find(session.dapp_instance->bytes);
    if (found == parked.end() || found->second.identity_key != session.identity_key) {
      return false;
    }
    session.dapp_id    = found->second.dapp_id;
    session.restorable = std::move(found->second.subscriptions);
    parked.erase(found);
    std::lock_guard<std::mutex> lock(cross_thread_mutex);
    dapp_associations[session.dapp_id] = session.association_id;
    return true;
  }

  mutable std::mutex                                 cross_thread_mutex;
  std::atomic<uint32_t>                              pending_xapp_count{0};
  std::deque<pending_xapp_control>                   pending_xapp_controls;
  std::function<void(const e3ap_dapp_report_event&)> report_handler;
  std::deque<e3ap_dapp_report_event>                 recent_reports;
  using xapp_response_handler_ptr = std::shared_ptr<const std::function<void(const e3ap_xapp_control_response_event&)>>;
  /// Shared, so that the server thread takes it with a reference count and calls it outside the mutex.
  xapp_response_handler_ptr xapp_response_handler;

  xapp_response_handler_ptr current_xapp_response_handler() noexcept
  {
    std::lock_guard<std::mutex> lock(cross_thread_mutex);
    return xapp_response_handler;
  }

  /// Tells the handler how an xApp control ended without an answer of its dApp.
  void end_xapp_control(const xapp_response_handler_ptr& handler,
                        e3ap_xapp_control_status         status,
                        uint16_t                         dapp_identifier,
                        uint64_t                         association_id,
                        uint64_t                         token,
                        uint32_t                         sequence_identifier) noexcept
  {
    if (!handler) {
      return;
    }
    try {
      e3ap_xapp_control_response_event event;
      event.dapp_identifier     = dapp_identifier;
      event.association_id      = association_id;
      event.received_ns         = monotonic_ns();
      event.status              = status;
      event.token               = token;
      event.sequence_identifier = sequence_identifier;
      (*handler)(event);
    } catch (...) {
    }
  }

  /// A dApp's answer to an xApp control that asked for one. The answer names the E3-PDU identifier and the RAN
  /// function of its control; one that names no control in flight is counted and goes no further, so that a
  /// repeated or late answer is never taken for the answer to another control.
  void handle_xapp_control_response(dapp_session& session, e3ap_control_response& body) noexcept
  {
    xapp_control_responses_received.fetch_add(1, std::memory_order_relaxed);
    const auto begin = session.awaited_answers.begin();
    const auto end   = begin + session.nof_awaited_answers;
    const auto found = body.fragment_index == 0
                           ? std::find_if(begin,
                                          end,
                                          [&](const auto& awaited) {
                                            return awaited.pdu_id == body.request_id &&
                                                   awaited.ran_function == body.ran_function_identifier;
                                          })
                           : end;
    if (found == end) {
      xapp_control_responses_unmatched.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    const dapp_session::awaited_answer awaited = *found;
    std::move(found + 1, end, found);
    --session.nof_awaited_answers;
    if (const auto handler = current_xapp_response_handler()) {
      try {
        e3ap_xapp_control_response_event event;
        event.dapp_identifier     = session.dapp_id;
        event.association_id      = session.association_id;
        event.received_ns         = monotonic_ns();
        event.response            = std::move(body);
        event.token               = awaited.token;
        event.sequence_identifier = awaited.sequence_identifier;
        (*handler)(event);
      } catch (...) {
      }
    }
  }

  /// Remembers that the dApp of \p session owes an answer. At the bound the oldest is given up.
  void await_xapp_answer(dapp_session& session, const dapp_session::awaited_answer& awaited) noexcept
  {
    if (session.nof_awaited_answers == session.awaited_answers.size()) {
      const dapp_session::awaited_answer oldest = session.awaited_answers.front();
      std::move(session.awaited_answers.begin() + 1, session.awaited_answers.end(), session.awaited_answers.begin());
      --session.nof_awaited_answers;
      xapp_controls_unanswered.fetch_add(1, std::memory_order_relaxed);
      end_xapp_control(current_xapp_response_handler(),
                       e3ap_xapp_control_status::unanswered,
                       session.dapp_id,
                       session.association_id,
                       oldest.token,
                       oldest.sequence_identifier);
    }
    session.awaited_answers[session.nof_awaited_answers++] = awaited;
  }

  /// Ends the xApp controls whose answers the dApp of a closing association owes.
  void abandon_awaited_xapp_answers(dapp_session& session) noexcept
  {
    if (session.nof_awaited_answers == 0) {
      return;
    }
    const auto handler = current_xapp_response_handler();
    for (std::size_t index = 0; index != session.nof_awaited_answers; ++index) {
      const auto& awaited = session.awaited_answers[index];
      xapp_controls_unanswered.fetch_add(1, std::memory_order_relaxed);
      end_xapp_control(handler,
                       e3ap_xapp_control_status::dapp_disconnected,
                       session.dapp_id,
                       session.association_id,
                       awaited.token,
                       awaited.sequence_identifier);
    }
    session.nof_awaited_answers = 0;
  }

  void handle_report(dapp_session&           session,
                     uint32_t                pdu_id,
                     std::optional<int64_t>  timestamp_ns,
                     const e3ap_dapp_report& body) noexcept
  {
    static_cast<void>(pdu_id);
    e3ap_dapp_report_event event;
    event.dapp_identifier         = session.dapp_id;
    event.dapp_name               = session.dapp_name;
    event.ran_function_identifier = body.ran_function_identifier;
    event.report_data             = body.report_data;
    event.timestamp_ns            = timestamp_ns;
    event.sequence_identifier     = body.sequence_identifier;
    event.received_ns             = monotonic_ns();
    event.association_id          = session.association_id;
    reports_received.fetch_add(1, std::memory_order_relaxed);
    std::function<void(const e3ap_dapp_report_event&)> handler;
    {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      if (recent_reports.size() >= maximum_recent_reports) {
        recent_reports.pop_front();
      }
      recent_reports.push_back(event);
      handler = report_handler;
    }
    if (handler) {
      handler(event);
    }
  }

  /// Queues an xApp control and wakes the agent. \p take_unheld also queues one for an identifier that no
  /// dApp holds, which the flush then drops and counts.
  e3ap_xapp_control_admission enqueue_xapp_control(e3ap_xapp_control_request&& request, bool take_unheld) noexcept
  {
    if (request.data.empty() || request.data.size() > e3ap_maximum_fragment_bytes) {
      return e3ap_xapp_control_admission::invalid;
    }
    {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      const uint64_t              association_id = dapp_associations[request.dapp_identifier];
      if (association_id == parked_association ||
          (request.expected_association_id != 0 && request.expected_association_id != association_id) ||
          (association_id == 0 && !take_unheld) || stopping.load(std::memory_order_relaxed)) {
        return e3ap_xapp_control_admission::dapp_not_connected;
      }
      if (pending_xapp_controls.size() >= maximum_pending_xapp_controls) {
        return e3ap_xapp_control_admission::overloaded;
      }
      try {
        if (!request.sequence_identifier) {
          request.sequence_identifier = next_sequence_identifier;
          next_sequence_identifier    = next_sequence_identifier == 0xffffffffU ? 1U : next_sequence_identifier + 1;
        }
        pending_xapp_controls.push_back({request.dapp_identifier,
                                         request.ran_function_identifier,
                                         std::move(request.data),
                                         association_id,
                                         request.sequence_identifier,
                                         request.request_ack,
                                         request.token});
      } catch (...) {
        return e3ap_xapp_control_admission::overloaded;
      }
      pending_xapp_count.fetch_add(1, std::memory_order_relaxed);
    }
    // The control leaves now, not at the next tick: the xApp's loop does not pay the timer period.
    if (transport != nullptr) {
      transport->wake();
    }
    return e3ap_xapp_control_admission::queued;
  }

  /// Ends the queued xApp controls of a closing association: the agent's timer does not run without an
  /// association, so they are not left for the next flush.
  void drop_queued_xapp_controls(const dapp_session& session) noexcept
  {
    if (pending_xapp_count.load(std::memory_order_relaxed) == 0) {
      return;
    }
    std::deque<pending_xapp_control> dropped;
    xapp_response_handler_ptr        handler;
    try {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      for (auto it = pending_xapp_controls.begin(); it != pending_xapp_controls.end();) {
        if (it->association_id == session.association_id) {
          dropped.push_back(std::move(*it));
          it = pending_xapp_controls.erase(it);
        } else {
          ++it;
        }
      }
      pending_xapp_count.store(static_cast<uint32_t>(pending_xapp_controls.size()), std::memory_order_relaxed);
      handler = xapp_response_handler;
    } catch (...) {
    }
    for (const auto& item : dropped) {
      xapp_controls_dropped.fetch_add(1, std::memory_order_relaxed);
      end_xapp_control(handler,
                       e3ap_xapp_control_status::not_delivered,
                       item.dapp_identifier,
                       item.association_id,
                       item.token,
                       item.sequence_identifier.value_or(0));
    }
  }

  /// Sends queued xApp control actions to their dApps. One whose dApp is gone, and every one once the agent
  /// stops (\p deliver false), is dropped, and its caller told.
  void flush_xapp_controls(std::vector<sctp_association*>& associations, bool deliver = true) noexcept
  {
    // One relaxed load per tick; the mutex is taken only when work is queued.
    if (pending_xapp_count.load(std::memory_order_relaxed) == 0) {
      return;
    }
    std::deque<pending_xapp_control> queued;
    xapp_response_handler_ptr        handler;
    {
      std::lock_guard<std::mutex> lock(cross_thread_mutex);
      queued.swap(pending_xapp_controls);
      pending_xapp_count.store(0, std::memory_order_relaxed);
      handler = xapp_response_handler;
    }
    for (auto& item : queued) {
      bool delivered = false;
      for (auto* association : associations) {
        auto* session = session_of(*association);
        if (!deliver || session == nullptr || !session->setup_done || session->dapp_id != item.dapp_identifier ||
            session->association_id != item.association_id) {
          continue;
        }
        e3ap_xapp_control_action action;
        action.dapp_identifier         = item.dapp_identifier;
        action.ran_function_identifier = item.ran_function_identifier;
        action.xapp_control_data       = std::move(item.data);
        action.sequence_identifier     = item.sequence_identifier;
        action.request_ack             = item.request_ack;
        uint32_t pdu_id                = 0;
        delivered = send_pdu(*association, *session, std::move(action), e3ap_procedure_stream, &pdu_id);
        if (delivered && item.request_ack) {
          await_xapp_answer(*session,
                            {pdu_id, item.sequence_identifier.value_or(0), item.token, item.ran_function_identifier});
        }
        break;
      }
      if (delivered) {
        xapp_controls_sent.fetch_add(1, std::memory_order_relaxed);
      } else {
        xapp_controls_dropped.fetch_add(1, std::memory_order_relaxed);
        end_xapp_control(handler,
                         e3ap_xapp_control_status::not_delivered,
                         item.dapp_identifier,
                         item.association_id,
                         item.token,
                         item.sequence_identifier.value_or(0));
      }
    }
  }

  void publish_connection(const dapp_session& session) noexcept
  {
    if (!connections) {
      return;
    }
    e3_connection_record record;
    record.association_id = session.association_id;
    record.opened_ns      = session.opened_ns;
    record.peer_address   = session.peer_address;
    record.setup_complete = session.setup_done;
    if (session.setup_done) {
      record.dapp_id   = session.dapp_id;
      record.dapp_name = session.dapp_name;
    }
    record.control_requests = session.control_requests;
    record.subscriptions.reserve(session.subscriptions.size());
    for (const auto& [id, subscription] : session.subscriptions) {
      e3_subscription_record item;
      item.subscription_id       = id;
      item.ran_function_id       = subscription.ran_function;
      item.telemetry_identifiers = subscription.request.telemetry_identifiers;
      record.subscriptions.push_back(std::move(item));
    }
    static_cast<void>(connections->upsert(std::move(record)));
  }

  /// \p pdu_id, when given, receives the E3-PDU identifier the message is sent under.
  bool send_pdu(sctp_association& association,
                dapp_session&     session,
                e3ap_message      message,
                uint16_t          stream,
                uint32_t*         pdu_id = nullptr) noexcept
  {
    e3ap_pdu pdu;
    pdu.id = session.take_pdu_id();
    if (pdu_id != nullptr) {
      *pdu_id = pdu.id;
    }
    if (session.peer_timestamps) {
      pdu.timestamp_ns = realtime_ns();
    }
    pdu.message  = std::move(message);
    auto encoded = session.encode(pdu);
    if (!encoded) {
      protocol_errors.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    return association.send(std::move(*encoded.value), stream);
  }

  bool
  send_reply(sctp_association& association, dapp_session& session, uint32_t request_id, e3ap_message message) noexcept
  {
    e3ap_pdu pdu;
    pdu.id = request_id;
    if (session.peer_timestamps) {
      pdu.timestamp_ns = realtime_ns();
    }
    pdu.message  = std::move(message);
    auto encoded = session.encode(pdu);
    if (!encoded) {
      protocol_errors.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    return association.send(std::move(*encoded.value), e3ap_procedure_stream);
  }

  /// Refuses a message that has no response of its own (a report, a release, a PDU that does not
  /// decode). E3-MessageAck is deprecated in the shared grammar and kept for exactly this: libe3
  /// reads it and logs the cause. Nothing is sent for such a message when it is accepted.
  void refuse(sctp_association& association,
              dapp_session&     session,
              uint32_t          request_id,
              e3ap_cause        cause,
              std::string       detail) noexcept
  {
    e3ap_message_ack reply;
    reply.request_id    = request_id;
    reply.response_code = e3ap_response_code::negative;
    reply.cause         = cause;
    reply.detail        = bounded_detail(std::move(detail));
    send_reply(association, session, request_id, reply);
  }

  /// Counts a control of a dApp that set up, in the counters of the RAN functions of the node.
  static void count_control(const dapp_session&                   session,
                            uint16_t                              ran_function,
                            bool                                  executed,
                            const std::optional<e3ap_radio_time>& applied) noexcept
  {
    if (!session.setup_done) {
      return;
    }
    std::optional<slot_time> slot;
    if (executed && applied && applied->slots_per_frame >= 10 && applied->slot < applied->slots_per_frame) {
      slot_time value;
      value.hyper_sfn  = applied->hyper_frame.value_or(0);
      value.sfn        = applied->frame;
      value.slot       = applied->slot;
      value.numerology = static_cast<uint8_t>(__builtin_ctz(applied->slots_per_frame / 10));
      slot             = value;
    }
    try {
      ocudu::ran_functions::function_counter_table::instance().count_control(
          ocudu::ran_functions::counted_interface::e3, ran_function, session.dapp_id, executed, slot);
    } catch (...) {
      // The control is answered whether or not it is counted.
    }
  }

  /// The one answer to a dApp control: sent when the control asked for it, and always when it is refused.
  void respond_control(sctp_association&         association,
                       dapp_session&             session,
                       uint32_t                  request_id,
                       uint16_t                  ran_function,
                       uint16_t                  control_id,
                       std::optional<e3ap_cause> refusal,
                       std::string               detail = {}) noexcept
  {
    if (refusal) {
      count_control(session, ran_function, false, std::nullopt);
    }
    e3ap_control_response response;
    response.request_id              = request_id;
    response.dapp_identifier         = session.setup_done ? session.dapp_id : uint16_t{1};
    response.ran_function_identifier = ran_function;
    response.control_identifier      = control_id;
    response.response_code           = refusal ? e3ap_response_code::negative : e3ap_response_code::positive;
    response.cause                   = refusal;
    response.detail                  = bounded_detail(std::move(detail));
    if (send_reply(association, session, request_id, response)) {
      control_responses_sent.fetch_add(1, std::memory_order_relaxed);
    }
  }

  /// Tells the dApp that the RAN ends the session, then closes: the dApp need not infer it from a
  /// dead link, and it knows not to count on its identifiers.
  void release_and_close(sctp_association& association, dapp_session& session) noexcept
  {
    if (session.setup_done && !session.released) {
      if (send_pdu(association, session, e3ap_release_message{session.dapp_id}, e3ap_procedure_stream)) {
        releases_sent.fetch_add(1, std::memory_order_relaxed);
      }
      session.released = true;
    }
    association.close();
  }

  /// Size of the fragments \p session is sent. The configured size is for peers that take
  /// fragments; any other peer takes a payload whole when it fits one message, and not at all
  /// when it does not.
  uint32_t fragment_bytes_for(const dapp_session& session) const noexcept
  {
    return session.grants(e3ap_capability::fragmentation) ? config.fragment_bytes : whole_payload_bytes;
  }

  /// Identity of the dApp of \p session, as the RAN functions see it.
  static e3_peer peer_of(const dapp_session& session) noexcept
  {
    return {session.association_id,
            session.dapp_id,
            session.capabilities.value_or(e3ap_capabilities{}),
            session.wire == wire_format::protobuf ? e3_peer_encoding::protobuf : e3_peer_encoding::aper};
  }

  // ------------------------------------------------------------------------
  // Procedures
  // ------------------------------------------------------------------------

  bool allocate_dapp_id_into(dapp_session& session) noexcept
  {
    const auto id = allocate_dapp_id(session);
    if (!id) {
      return false;
    }
    session.dapp_id = *id;
    return true;
  }

  e3_ran_function* function_of(uint16_t ran_function) const noexcept
  {
    for (const auto& function : functions) {
      if (function->definition().ran_function_identifier == ran_function) {
        return function.get();
      }
    }
    return nullptr;
  }

  void handle_setup(sctp_association&         association,
                    dapp_session&             session,
                    uint32_t                  pdu_id,
                    const e3ap_setup_request& request) noexcept
  {
    expire_parked();
    e3ap_setup_response response;
    response.request_id            = pdu_id;
    response.ran_identifier        = config.ran_identifier;
    response.e3ap_protocol_version = std::string(e3ap_version_string);
    const auto reject              = [&](e3ap_cause cause, std::string detail) {
      response.cause  = cause;
      response.detail = std::move(detail);
      setups_rejected.fetch_add(1, std::memory_order_relaxed);
    };
    bool        unauthorised = false;
    std::string role_detail;
    if (session.setup_done) {
      reject(e3ap_cause::setup_already_complete, "association already completed E3 setup");
    } else if (!protocol_version_supported(request.e3ap_protocol_version)) {
      reject(e3ap_cause::unsupported_protocol_version, "unsupported E3AP protocol version; expected 1.x");
    } else if (!resolve_grant(session, role_detail)) {
      unauthorised = true;
      reject(e3ap_cause::authorization_rejected, "no role for this dApp");
    } else {
      session.dapp_instance = request.dapp_instance;
      const bool restored   = restore_into(session);
      if (!restored && session.dapp_instance) {
        // The same dApp instance on a live association of the same identity: that association is stale, and is
        // closed. Another identity cannot claim the instance.
        for (const auto& [association_id, instance] : live_instances) {
          const auto owner = live_identities.find(association_id);
          if (instance == session.dapp_instance->bytes && owner != live_identities.end() &&
              owner->second == session.identity_key) {
            superseded.push_back(association_id);
          }
        }
      }
      if (!restored && !allocate_dapp_id_into(session)) {
        reject(e3ap_cause::resource_exhausted, "no dApp identifier is free");
      } else {
        session.setup_done = true;
        if (restored) {
          sessions_restored.fetch_add(1, std::memory_order_relaxed);
        }
        if (session.dapp_instance) {
          live_instances[session.association_id] = session.dapp_instance->bytes;
        }
        live_identities[session.association_id] = session.identity_key;
        if (session.wire == wire_format::protobuf) {
          protobuf_setups_completed.fetch_add(1, std::memory_order_relaxed);
        }
        session.dapp_name        = request.dapp_name;
        response.response_code   = e3ap_response_code::positive;
        response.dapp_identifier = session.dapp_id;
        for (const auto& function : functions) {
          // A dApp is told of the functions, telemetry and controls that its role lets it use.
          const auto& definition = function->definition();
          if (!session.grant->may_use(definition.ran_function_identifier)) {
            continue;
          }
          response.ran_functions.push_back(definition);
          if (!session.grant->is_unrestricted()) {
            auto&          listed = response.ran_functions.back();
            const uint16_t id     = definition.ran_function_identifier;
            listed.telemetry_identifiers.erase(
                std::remove_if(listed.telemetry_identifiers.begin(),
                               listed.telemetry_identifiers.end(),
                               [&](uint16_t item) { return !session.grant->may_subscribe(id, item); }),
                listed.telemetry_identifiers.end());
            listed.control_identifiers.erase(
                std::remove_if(listed.control_identifiers.begin(),
                               listed.control_identifiers.end(),
                               [&](uint16_t item) { return !session.grant->may_control(id, item); }),
                listed.control_identifiers.end());
          }
        }
        response.ran_functions_present = true;
        if (request.capabilities) {
          // The dApp knows the shared grammar: grant what both sides implement, and say so.
          session.capabilities = *request.capabilities & supported_capabilities;
          // A region reaches a dApp over the data channel only: one capability is of no use without the other.
          if (session.grants(e3ap_capability::by_reference) != session.grants(e3ap_capability::data_channel)) {
            session.capabilities->reset(e3ap_capability::by_reference);
            session.capabilities->reset(e3ap_capability::data_channel);
          }
          // Delivery by reference needs a role that allows it and, on a DTLS endpoint, an authenticated peer.
          if (!session.grant->by_reference() || (config.transport.dtls && !session.identity.authenticated())) {
            session.capabilities->reset(e3ap_capability::by_reference);
            session.capabilities->reset(e3ap_capability::data_channel);
          }
          if (session.grants(e3ap_capability::data_channel)) {
            const auto token =
                channel != nullptr
                    ? channel->issue_token(session.association_id, session.dapp_id, data_channel_uid_of(session))
                    : std::optional<management::identifier>{};
            if (token) {
              response.data_channel = e3ap_data_channel{channel->path(), *token};
              try {
                channel_sessions[session.association_id] = &session;
              } catch (...) {
                // A refusal of the channel for this dApp is then counted by the channel only.
              }
            } else {
              session.capabilities->reset(e3ap_capability::by_reference);
              session.capabilities->reset(e3ap_capability::data_channel);
            }
          }
          response.capabilities = session.capabilities;
          response.ran_instance = ran_instance;
          if (session.grants(e3ap_capability::fragmentation)) {
            response.maximum_payload_bytes  = config.maximum_payload_bytes;
            response.maximum_fragment_bytes = config.fragment_bytes;
          }
        } else {
          root_grammar_setups_completed.fetch_add(1, std::memory_order_relaxed);
          // A peer of the root grammar is told nothing it has no field for.
          for (auto& function : response.ran_functions) {
            function.ran_function_name.clear();
            function.ran_function_version.clear();
            function.ran_function_oid.clear();
          }
        }
        setups_completed.fetch_add(1, std::memory_order_relaxed);
      }
    }
    publish_connection(session);
    if (session.setup_done) {
      audit_session(session, ocudu::ran_functions::audit_event::association_up, true, 0, 0, 0, session.dapp_name);
    } else if (unauthorised) {
      authorization_refusals.fetch_add(1, std::memory_order_relaxed);
      audit_session(session,
                    ocudu::ran_functions::audit_event::association_refused,
                    false,
                    0,
                    0,
                    static_cast<uint16_t>(e3ap_cause::authorization_rejected),
                    role_detail,
                    std::nullopt,
                    std::nullopt,
                    ocudu::ran_functions::audit_refusal::no_role);
    }
    send_reply(association, session, pdu_id, response);
    if (unauthorised) {
      // A peer without a role has nothing to do here.
      association.close();
    }
    if (!session.setup_done) {
      // A refused proposal must not pin its encoding for a corrected setup request.
      session.wire_bound = false;
      session.dapp_instance.reset();
    }
  }

  /// Resolves the authority of the dApp of \p session. False, with the reason in \p detail, when it has none.
  bool resolve_grant(dapp_session& session, std::string& detail)
  {
    session.identity_key = session.identity.key();
    if (!config.authority) {
      session.grant = ocudu::ran_functions::authority_grant::unrestricted();
    } else {
      session.grant = config.authority->resolve(session.identity, served, &detail);
    }
    if (session.grant) {
      ocudu::ran_functions::audit_record::set_text(session.audit_peer,
                                                   session.identity.describe() + " role=" + session.grant->role());
    }
    return session.grant.has_value();
  }

  /// User that the data channel of the dApp must present: the one of its role binding, otherwise the one of the
  /// channel.
  std::optional<uid_t> data_channel_uid_of(const dapp_session& session) const noexcept
  {
    if (session.grant && session.grant->data_channel_uid()) {
      return static_cast<uid_t>(*session.grant->data_channel_uid());
    }
    return std::nullopt;
  }

  /// Records an event of a dApp in the audit log.
  void audit_session(const dapp_session&                    session,
                     ocudu::ran_functions::audit_event      event,
                     bool                                   positive,
                     uint16_t                               ran_function,
                     uint16_t                               item,
                     uint16_t                               cause,
                     const std::string&                     detail,
                     const std::optional<e3ap_time_target>& target  = std::nullopt,
                     const std::optional<e3ap_radio_time>&  applied = std::nullopt,
                     ocudu::ran_functions::audit_refusal refusal = ocudu::ran_functions::audit_refusal::other) noexcept
  {
    try {
      ocudu::ran_functions::audit_record record;
      record.event        = event;
      record.interface    = ocudu::ran_functions::control_interface::e3;
      record.association  = session.association_id;
      record.peer_id      = session.dapp_id;
      record.ran_function = ran_function;
      record.item         = item;
      record.positive     = positive;
      record.cause        = cause;
      record.refusal      = refusal;
      if (target && std::holds_alternative<e3ap_radio_time>(*target)) {
        record.target_slot = slot_of(std::get<e3ap_radio_time>(*target));
      }
      if (applied) {
        record.applied_slot = slot_of(*applied);
      }
      if (session.audit_peer[0] != '\0') {
        record.peer = session.audit_peer;
      } else {
        ocudu::ran_functions::audit_record::set_text(record.peer, session.identity.describe());
      }
      ocudu::ran_functions::audit_record::set_text(record.detail, detail);
      ocudu::ran_functions::audit_log::instance().record_for(session.counters.get(), record);
    } catch (...) {
      // The audit text could not be made; the procedure goes on.
    }
  }

  static slot_time slot_of(const e3ap_radio_time& time) noexcept
  {
    slot_time value;
    if (time.slots_per_frame >= 10 && time.slots_per_frame <= 160 && time.slot < time.slots_per_frame) {
      value.hyper_sfn  = time.hyper_frame.value_or(0);
      value.sfn        = time.frame;
      value.slot       = time.slot;
      value.numerology = static_cast<uint8_t>(__builtin_ctz(time.slots_per_frame / 10));
    }
    return value;
  }

  /// Outcome of admitting a subscription request.
  struct admission {
    std::optional<subscription_state>   created;
    e3ap_cause                          cause{e3ap_cause::unspecified};
    std::string                         detail;
    ocudu::ran_functions::audit_refusal refusal{ocudu::ran_functions::audit_refusal::other};
  };

  admission refused(e3ap_cause                          cause,
                    std::string                         detail,
                    ocudu::ran_functions::audit_refusal refusal = ocudu::ran_functions::audit_refusal::other) const
  {
    return {std::nullopt, cause, std::move(detail), refusal};
  }

  /// Validates \p request against the function it names, has the function admit it and sends the
  /// dApp the shared regions that the subscription delivers through.
  admission
  admit(dapp_session& session, const e3ap_subscription_request& request, uint16_t subscription_id, uint8_t generation)
  {
    auto* function = function_of(request.ran_function_identifier);
    if (function == nullptr) {
      return refused(e3ap_cause::unsupported_ran_function, "unknown RAN function");
    }
    if (!session.grant->may_use(request.ran_function_identifier)) {
      return refused(e3ap_cause::authorization_rejected,
                     "the role of this dApp does not grant this RAN function",
                     ocudu::ran_functions::audit_refusal::function_not_granted);
    }
    if (request.telemetry_identifiers.empty() && request.control_identifiers.empty()) {
      return refused(e3ap_cause::invalid_request, "a subscription names at least one telemetry or control");
    }
    const auto advertised = [](const std::vector<uint16_t>& list, uint16_t id) {
      return std::find(list.begin(), list.end(), id) != list.end();
    };
    const auto& definition = function->definition();
    for (const uint16_t control_id : request.control_identifiers) {
      if (!advertised(definition.control_identifiers, control_id)) {
        return refused(e3ap_cause::unsupported_identifier,
                       "the RAN function has no control " + std::to_string(control_id));
      }
    }
    for (const uint16_t telemetry_id : request.telemetry_identifiers) {
      if (!advertised(definition.telemetry_identifiers, telemetry_id)) {
        return refused(e3ap_cause::unsupported_identifier,
                       "unknown telemetry identifier " + std::to_string(telemetry_id));
      }
    }
    const uint16_t function_id = request.ran_function_identifier;
    for (const uint16_t telemetry_id : request.telemetry_identifiers) {
      if (!session.grant->may_subscribe(function_id, telemetry_id)) {
        return refused(e3ap_cause::authorization_rejected,
                       "the role of this dApp does not grant telemetry " + std::to_string(telemetry_id),
                       ocudu::ran_functions::audit_refusal::telemetry_not_granted);
      }
    }
    for (const uint16_t control_id : request.control_identifiers) {
      if (!session.grant->may_control(function_id, control_id)) {
        return refused(e3ap_cause::authorization_rejected,
                       "the role of this dApp does not grant control " + std::to_string(control_id),
                       ocudu::ran_functions::audit_refusal::control_not_granted);
      }
    }
    if (request.time_alignment && !session.grants(e3ap_capability::radio_time)) {
      return refused(e3ap_cause::invalid_request, "slot-aligned subscriptions need the radioTime capability");
    }
    const bool by_reference = request.delivery_mode == e3ap_delivery_mode::by_reference;
    if (by_reference && !session.grant->by_reference()) {
      return refused(e3ap_cause::authorization_rejected,
                     "the role of this dApp does not grant delivery by reference",
                     ocudu::ran_functions::audit_refusal::data_channel);
    }
    if (by_reference && !session.grants(e3ap_capability::by_reference)) {
      return refused(e3ap_cause::invalid_request, "delivery by reference needs the byReference capability");
    }

    e3_subscription_context context;
    context.peer            = peer_of(session);
    context.subscription_id = subscription_id;
    context.generation      = generation;
    context.region_owner    = config.isolate_regions ? session.association_id : 0;
    if (by_reference) {
      // The descriptors of the regions travel before the response. A dApp that has not collected its data channel
      // could not map them: it is told to connect first. Its hello may be waiting on the socket right now.
      if (channel != nullptr) {
        channel->service();
      }
      if (channel == nullptr || !channel->connected(session.association_id)) {
        subscriptions_without_data_channel.fetch_add(1, std::memory_order_relaxed);
        return refused(e3ap_cause::invalid_request,
                       "connect the data channel of the setup response and wait for its hello acknowledgement before "
                       "subscribing by reference",
                       ocudu::ran_functions::audit_refusal::data_channel);
      }
      context.regions = &regions;
      context.minimum_by_reference_bytes =
          request.minimum_by_reference_bytes.value_or(config.default_minimum_by_reference_bytes);
    }
    auto admitted = function->admit(context, request);
    if (!admitted.subscription) {
      return refused(admitted.cause, std::move(admitted.detail));
    }

    subscription_state created;
    created.subscription_id = subscription_id;
    created.ran_function    = request.ran_function_identifier;
    try {
      created.counter = ocudu::ran_functions::function_counter_table::instance().open_subscription(
          {ocudu::ran_functions::counted_interface::e3,
           request.ran_function_identifier,
           session.dapp_id,
           subscription_id});
    } catch (...) {
      // Without its row the subscription is served and not counted.
    }
    created.control_ids = request.control_identifiers;
    created.request     = request;
    created.request_key = request_key(request);
    created.generation  = generation;
    created.handle      = std::move(admitted.subscription);
    created.sequences.reserve(request.telemetry_identifiers.size());
    for (const uint16_t telemetry_id : request.telemetry_identifiers) {
      created.sequences.emplace_back(telemetry_id, 0);
    }
    if (by_reference) {
      created.regions = created.handle->regions();
      auto failure    = hold_regions(session, created.regions);
      if (!failure.empty()) {
        return refused(e3ap_cause::resource_exhausted, std::move(failure));
      }
    }
    if (request.subscription_time_s.value_or(0) != 0) {
      created.expires_at = std::chrono::steady_clock::now() + std::chrono::seconds(*request.subscription_time_s);
    }
    return {std::move(created), e3ap_cause::unspecified, {}};
  }

  /// Records a refused subscription in the audit log.
  void audit_subscription_refusal(
      const dapp_session&                 session,
      uint16_t                            ran_function,
      const e3ap_subscription_request&    request,
      e3ap_cause                          cause,
      const std::string&                  detail,
      ocudu::ran_functions::audit_refusal refusal = ocudu::ran_functions::audit_refusal::other) noexcept
  {
    if (cause == e3ap_cause::authorization_rejected) {
      authorization_refusals.fetch_add(1, std::memory_order_relaxed);
    }
    const uint16_t item = !request.telemetry_identifiers.empty() ? request.telemetry_identifiers.front()
                          : !request.control_identifiers.empty() ? request.control_identifiers.front()
                                                                 : uint16_t{0};
    audit_session(session,
                  ocudu::ran_functions::audit_event::subscription_refused,
                  false,
                  ran_function,
                  item,
                  static_cast<uint16_t>(cause),
                  detail,
                  std::nullopt,
                  std::nullopt,
                  refusal);
  }

  /// What a positive subscription response says about \p subscription.
  static void describe(e3ap_subscription_response& response, const subscription_state& subscription)
  {
    response.response_code           = e3ap_response_code::positive;
    response.subscription_id         = subscription.subscription_id;
    response.telemetry_identifiers   = subscription.request.telemetry_identifiers;
    response.control_identifiers     = subscription.control_ids;
    response.ran_function_identifier = subscription.ran_function;
    response.periodicity             = subscription.handle->granted_interval();
    if (!subscription.regions.empty()) {
      response.shared_region = subscription.regions.front()->descriptor();
    }
  }

  void handle_subscription(sctp_association&                association,
                           dapp_session&                    session,
                           uint32_t                         pdu_id,
                           const e3ap_subscription_request& request) noexcept
  {
    e3ap_subscription_response response;
    response.request_id      = pdu_id;
    response.dapp_identifier = session.dapp_id;
    const auto reject        = [&](e3ap_cause                          cause,
                            std::string                         detail,
                            ocudu::ran_functions::audit_refusal refusal = ocudu::ran_functions::audit_refusal::other) {
      audit_subscription_refusal(session, request.ran_function_identifier, request, cause, detail, refusal);
      response.cause  = cause;
      response.detail = bounded_detail(std::move(detail));
      send_reply(association, session, pdu_id, response);
    };
    if (!session.setup_done) {
      response.dapp_identifier = request.dapp_identifier;
      return reject(e3ap_cause::setup_required, "complete E3 setup before subscribing");
    }
    if (request.dapp_identifier != session.dapp_id) {
      return reject(e3ap_cause::invalid_request, "dApp identifier does not match this association");
    }
    expire_subscriptions(session);
    // The same request again is the subscription the dApp already holds, not a second one: a
    // dApp that lost the response, or re-subscribes after a reconnect, gets the same identifier.
    const uint64_t key = request_key(request);
    for (const auto& [id, subscription] : session.subscriptions) {
      if (subscription.request_key == key) {
        subscriptions_repeated.fetch_add(1, std::memory_order_relaxed);
        describe(response, subscription);
        send_reply(association, session, pdu_id, response);
        return;
      }
    }
    if (session.subscriptions.size() >= config.maximum_subscriptions_per_dapp) {
      return reject(e3ap_cause::resource_exhausted, "subscription limit for this dApp reached");
    }
    // A returning dApp takes up the identifier this request had before the association was lost.
    // The identifier stays kept for the request until it is admitted: a refusal does not forfeit it.
    uint16_t subscription_id = 0;
    auto     restored        = session.restorable.end();
    for (auto it = session.restorable.begin(); it != session.restorable.end(); ++it) {
      if (it->first == key && session.subscriptions.count(it->second) == 0) {
        subscription_id = it->second;
        restored        = it;
        break;
      }
    }
    if (subscription_id == 0) {
      // Find a free identifier; wrapping must never revoke another live subscription.
      const auto held = [&](uint16_t id) {
        return session.subscriptions.count(id) != 0 ||
               std::any_of(session.restorable.begin(), session.restorable.end(), [id](const auto& item) {
                 return item.second == id;
               });
      };
      while (held(session.next_subscription_id)) {
        session.next_subscription_id = session.next_subscription_id == 65535 ? 1 : session.next_subscription_id + 1;
      }
      subscription_id              = session.next_subscription_id;
      session.next_subscription_id = subscription_id == 65535 ? 1 : subscription_id + 1;
    }
    auto admitted = admit(session, request, subscription_id, 0);
    if (!admitted.created) {
      return reject(admitted.cause, std::move(admitted.detail), admitted.refusal);
    }
    if (restored != session.restorable.end()) {
      session.restorable.erase(restored);
    }
    auto& stored = session.subscriptions[subscription_id] = std::move(*admitted.created);
    subscriptions_created.fetch_add(1, std::memory_order_relaxed);
    live_subscriptions.fetch_add(1, std::memory_order_relaxed);
    publish_connection(session);
    describe(response, stored);
    send_reply(association, session, pdu_id, response);
  }

  /// Changes a subscription in place. The new store subscriptions are admitted first and the old
  /// ones drained into the association before they are dropped, so no object is lost in between;
  /// the objects both hold are passed over by the new ones (\ref stream_binding::taken_before).
  void handle_subscription_modification(sctp_association&                     association,
                                        dapp_session&                         session,
                                        uint32_t                              pdu_id,
                                        const e3ap_subscription_modification& modification) noexcept
  {
    e3ap_subscription_response response;
    response.request_id      = pdu_id;
    response.dapp_identifier = session.setup_done ? session.dapp_id : modification.dapp_identifier;
    response.subscription_id = modification.subscription_id;
    const auto reject        = [&](e3ap_cause                          cause,
                            std::string                         detail,
                            ocudu::ran_functions::audit_refusal refusal = ocudu::ran_functions::audit_refusal::other) {
      const auto found_subscription = session.subscriptions.find(modification.subscription_id);
      if (found_subscription != session.subscriptions.end()) {
        audit_subscription_refusal(session,
                                   found_subscription->second.ran_function,
                                   found_subscription->second.request,
                                   cause,
                                   detail,
                                   refusal);
      } else {
        audit_subscription_refusal(session, 0, e3ap_subscription_request{}, cause, detail, refusal);
      }
      response.cause  = cause;
      response.detail = bounded_detail(std::move(detail));
      send_reply(association, session, pdu_id, response);
    };
    if (!session.setup_done) {
      return reject(e3ap_cause::setup_required, "complete E3 setup first");
    }
    if (!session.grants(e3ap_capability::subscription_modification)) {
      return reject(e3ap_cause::invalid_request, "the subscriptionModification capability was not negotiated");
    }
    if (modification.dapp_identifier != session.dapp_id) {
      return reject(e3ap_cause::invalid_request, "dApp identifier mismatch");
    }
    expire_subscriptions(session);
    auto found = session.subscriptions.find(modification.subscription_id);
    if (found == session.subscriptions.end()) {
      return reject(e3ap_cause::not_found, "subscription does not exist");
    }
    auto&                     current = found->second;
    e3ap_subscription_request request = current.request;
    if (modification.subscription_time_s) {
      request.subscription_time_s = modification.subscription_time_s;
    }
    if (modification.periodicity) {
      request.periodicity = modification.periodicity;
    }
    if (!modification.subscription_data.empty()) {
      request.subscription_data = modification.subscription_data;
    }
    if (modification.delivery_mode) {
      request.delivery_mode = modification.delivery_mode;
    }
    if (modification.minimum_by_reference_bytes) {
      request.minimum_by_reference_bytes = modification.minimum_by_reference_bytes;
    }
    if (modification.time_alignment) {
      request.time_alignment = modification.time_alignment;
    }
    const uint64_t key = request_key(request);
    for (const auto& [id, other] : session.subscriptions) {
      if (id != modification.subscription_id && other.request_key == key) {
        return reject(e3ap_cause::duplicate, "another subscription of this dApp already has these parameters");
      }
    }
    auto admitted = admit(session, request, modification.subscription_id, static_cast<uint8_t>(current.generation + 1));
    if (!admitted.created) {
      // Refused: the subscription goes on exactly as it was, its regions included.
      return reject(admitted.cause, std::move(admitted.detail), admitted.refusal);
    }
    if (!modification.subscription_time_s) {
      // The duration was not changed, so the subscription ends when it was due to: admitting the
      // unchanged duration again must not start it over.
      admitted.created->expires_at = current.expires_at;
    }
    // From the admission on the function serves the subscription as it was and as it will be. What
    // the old one holds leaves under the parameters it was captured with, and the new one takes
    // over where its predecessor stopped: nothing is lost in between, nothing sent twice.
    drain_subscription(association, session, current);
    admitted.created->handle->succeed(*current.handle);
    // The streams go on under the same subscription identifier, so their indications go on being numbered and
    // counted.
    admitted.created->sequences = std::move(current.sequences);
    admitted.created->counter   = std::move(current.counter);
    // The new subscription holds its regions already: one that both use stays with the dApp.
    release_regions(session, current.regions);
    current = std::move(*admitted.created);
    subscriptions_modified.fetch_add(1, std::memory_order_relaxed);
    publish_connection(session);
    describe(response, current);
    send_reply(association, session, pdu_id, response);
  }

  void remove_subscription(dapp_session& session, subscription_state& subscription) noexcept
  {
    release_regions(session, subscription.regions);
    subscription.regions.clear();
    subscription.handle.reset();
    subscriptions_removed.fetch_add(1, std::memory_order_relaxed);
    if (live_subscriptions.load(std::memory_order_relaxed) != 0) {
      live_subscriptions.fetch_sub(1, std::memory_order_relaxed);
    }
  }

  /// Runs only on the carrier worker, never on a radio producer. Reuse the
  /// normal removal path so expiry returns store demand, SHM and admission
  /// budgets just like delete/release. It does not synthesize a delete reply.
  void expire_subscriptions(dapp_session& session) noexcept
  {
    const auto now     = std::chrono::steady_clock::now();
    bool       changed = false;
    for (auto it = session.subscriptions.begin(); it != session.subscriptions.end();) {
      if (it->second.expires_at && now >= *it->second.expires_at) {
        remove_subscription(session, it->second);
        it = session.subscriptions.erase(it);
        subscriptions_expired.fetch_add(1, std::memory_order_relaxed);
        changed = true;
      } else {
        ++it;
      }
    }
    if (changed) {
      publish_connection(session);
    }
  }

  /// A delete is confirmed, or refused, with an E3-SubscriptionResponse that names the
  /// subscription: the one response every peer's state machine waits for.
  void handle_subscription_delete(sctp_association&               association,
                                  dapp_session&                   session,
                                  uint32_t                        pdu_id,
                                  const e3ap_subscription_delete& request) noexcept
  {
    e3ap_subscription_response response;
    response.request_id      = pdu_id;
    response.dapp_identifier = session.setup_done ? session.dapp_id : request.dapp_identifier;
    response.subscription_id = request.subscription_id;
    const auto reject        = [&](e3ap_cause cause, const char* detail) {
      response.cause  = cause;
      response.detail = detail;
      send_reply(association, session, pdu_id, response);
    };
    if (!session.setup_done) {
      return reject(e3ap_cause::setup_required, "complete E3 setup first");
    }
    if (request.dapp_identifier != session.dapp_id) {
      return reject(e3ap_cause::invalid_request, "dApp identifier mismatch");
    }
    expire_subscriptions(session);
    auto found = session.subscriptions.find(request.subscription_id);
    if (found == session.subscriptions.end()) {
      return reject(e3ap_cause::not_found, "subscription does not exist");
    }
    response.ran_function_identifier = found->second.ran_function;
    remove_subscription(session, found->second);
    session.subscriptions.erase(found);
    publish_connection(session);
    response.response_code = e3ap_response_code::positive;
    send_reply(association, session, pdu_id, response);
  }

  void handle_control(sctp_association&               association,
                      dapp_session&                   session,
                      uint32_t                        pdu_id,
                      const e3ap_dapp_control_action& action) noexcept
  {
    ++session.control_requests;
    // A control is answered once. The fragments that follow one that was refused belong to a control that already
    // has its answer, and are dropped. One record per association and a deadline bound what that costs.
    if (session.refused) {
      const bool follows = session.refused->pdu_id == pdu_id && action.fragment_index != 0 &&
                           action.fragment_count != 1 &&
                           monotonic_ns() - session.refused->refused_ns <= control_assembly_timeout_ns();
      if (!follows || action.fragment_index + 1U >= action.fragment_count) {
        session.refused.reset();
      }
      if (follows) {
        control_fragments_discarded.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    const auto refuse_control = [&](e3ap_cause                          cause,
                                    std::string                         detail,
                                    ocudu::ran_functions::audit_refusal refusal =
                                        ocudu::ran_functions::audit_refusal::other) {
      if (action.fragment_count != 1 && action.fragment_index + 1U < action.fragment_count) {
        session.refused = dapp_session::refused_control{pdu_id, monotonic_ns()};
      }
      if (cause == e3ap_cause::authorization_rejected) {
        authorization_refusals.fetch_add(1, std::memory_order_relaxed);
      }
      audit_session(session,
                    ocudu::ran_functions::audit_event::control_refused,
                    false,
                    action.ran_function_identifier,
                    action.control_identifier,
                    static_cast<uint16_t>(cause),
                    detail,
                    action.target_time,
                    std::nullopt,
                    refusal);
      respond_control(association,
                      session,
                      pdu_id,
                      action.ran_function_identifier,
                      action.control_identifier,
                      cause,
                      std::move(detail));
    };
    if (!session.setup_done) {
      return refuse_control(e3ap_cause::setup_required, "complete E3 setup first");
    }
    if (action.dapp_identifier != session.dapp_id) {
      return refuse_control(e3ap_cause::invalid_request, "dApp identifier mismatch");
    }
    auto* function = function_of(action.ran_function_identifier);
    if (function == nullptr || function->definition().control_identifiers.empty()) {
      return refuse_control(e3ap_cause::unsupported_ran_function, "no control endpoint for this RAN function");
    }
    const auto& control_ids = function->definition().control_identifiers;
    if (std::find(control_ids.begin(), control_ids.end(), action.control_identifier) == control_ids.end()) {
      return refuse_control(e3ap_cause::unsupported_identifier, "unknown control identifier");
    }
    if (!session.grant->may_control(action.ran_function_identifier, action.control_identifier)) {
      session.control.reset();
      return refuse_control(e3ap_cause::authorization_rejected,
                            "the role of this dApp does not grant this control",
                            ocudu::ran_functions::audit_refusal::control_not_granted);
    }
    const auto traits = function->traits();
    if (action.target_time || action.validity_slots) {
      if (!session.grants(e3ap_capability::radio_time)) {
        return refuse_control(e3ap_cause::invalid_request, "a target slot needs the radioTime capability");
      }
      if (!traits.timed_controls) {
        return refuse_control(e3ap_cause::invalid_request, "this control cannot be applied at a target slot");
      }
    }
    if (action.fragment_count != 1 && !session.grants(e3ap_capability::fragmentation)) {
      session.control.reset();
      return refuse_control(e3ap_cause::protocol_error, "fragmented control without the fragmentation capability");
    }
    const uint32_t total = action.payload_bytes.value_or(static_cast<uint32_t>(action.action_data.size()));
    if (total == 0 || total > config.maximum_payload_bytes || total > traits.maximum_control_bytes) {
      session.control.reset();
      return refuse_control(e3ap_cause::payload_too_large, "control exceeds the payload bound");
    }
    if (action.fragment_index == 0) {
      control_assembly assembly;
      assembly.pdu_id         = pdu_id;
      assembly.ran_function   = action.ran_function_identifier;
      assembly.control_id     = action.control_identifier;
      assembly.fragment_count = action.fragment_count;
      assembly.payload_bytes  = total;
      assembly.request_ack    = action.request_ack;
      assembly.target_time    = action.target_time;
      assembly.validity_slots = action.validity_slots;
      assembly.started_ns     = monotonic_ns();
      // Grow with the fragments that actually arrive instead of committing the
      // full declared size on fragment 0: a peer that never sends fragment 1
      // must not pin megabytes of reserved-but-unused memory per association.
      assembly.bytes.reserve(std::min<uint32_t>(total, 64 * 1024));
      session.control = std::move(assembly);
    }
    // A fragment belongs to the control of its PDU identifier only if it names its RAN function and its control:
    // the checks above were made for what the fragment names, and the whole is executed as what fragment 0 named.
    if (!session.control || session.control->pdu_id != pdu_id || session.control->next_index != action.fragment_index ||
        session.control->fragment_count != action.fragment_count || session.control->payload_bytes != total ||
        session.control->ran_function != action.ran_function_identifier ||
        session.control->control_id != action.control_identifier ||
        session.control->bytes.size() + action.action_data.size() > total) {
      session.control.reset();
      protocol_errors.fetch_add(1, std::memory_order_relaxed);
      return refuse_control(e3ap_cause::protocol_error, "control fragments are inconsistent");
    }
    session.control->bytes.insert(session.control->bytes.end(), action.action_data.begin(), action.action_data.end());
    ++session.control->next_index;
    if (session.control->next_index != session.control->fragment_count) {
      // wait for the remaining fragments; one response answers the whole action
      return;
    }
    control_assembly complete = std::move(*session.control);
    session.control.reset();
    if (complete.bytes.size() != complete.payload_bytes) {
      protocol_errors.fetch_add(1, std::memory_order_relaxed);
      return refuse_control(e3ap_cause::protocol_error, "control payload length mismatch");
    }
    if (pending_controls.size() >= maximum_pending_controls) {
      control_failures.fetch_add(1, std::memory_order_relaxed);
      return refuse_control(e3ap_cause::resource_exhausted, "too many controls wait for their outcome");
    }

    pending_control pending;
    pending.association_id = session.association_id;
    pending.dapp_id        = session.dapp_id;
    pending.pdu_id         = pdu_id;
    pending.ran_function   = complete.ran_function;
    pending.control_id     = complete.control_id;
    pending.request_ack    = complete.request_ack;
    pending.target         = complete.target_time;

    e3_control_request request;
    request.peer           = peer_of(session);
    request.token          = next_control_token++;
    request.control_id     = complete.control_id;
    request.data           = complete.bytes;
    request.target_time    = complete.target_time;
    request.validity_slots = complete.validity_slots;
    // Published once per complete action rather than per inbound fragment, and before the function
    // runs, so that a control that reads the connections sees itself: publish_connection takes the
    // registry mutex and deep-copies the record, so a fragmented action must not multiply that cost.
    publish_connection(session);
    auto outcome = function->execute(request);
    if (outcome && outcome->malformed) {
      control_failures.fetch_add(1, std::memory_order_relaxed);
      return refuse_control(outcome->cause, std::move(outcome->detail));
    }
    control_requests.fetch_add(1, std::memory_order_relaxed);
    if (!outcome) {
      // The function answers from a later poll, under the token of the request.
      pending_controls.emplace(request.token, pending);
      return;
    }
    finish_control(association, session, pending, std::move(*outcome));
  }

  uint64_t control_assembly_timeout_ns() const noexcept
  {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(config.control_assembly_timeout).count());
  }

  /// A control whose outcome its RAN function has not produced yet.
  struct pending_control {
    uint64_t association_id{};
    uint16_t dapp_id{};
    uint32_t pdu_id{};
    uint16_t ran_function{};
    uint16_t control_id{};
    bool     request_ack{};
    /// Slot that the control named, for the audit log.
    std::optional<e3ap_time_target> target;
  };
  static constexpr std::size_t        maximum_pending_controls = 1024;
  std::map<uint64_t, pending_control> pending_controls;
  uint64_t                            next_control_token{1};

  /// One answer per control, when the service model has its outcome. A control that did not ask is
  /// answered only when it failed. A negative answer still carries the outcome of the service
  /// model when it has one, which says more about the failure than the E3 cause can.
  void finish_control(sctp_association&      association,
                      dapp_session&          session,
                      const pending_control& control,
                      e3_control_outcome     result) noexcept
  {
    const bool accepted = result.positive;
    if (!accepted) {
      control_failures.fetch_add(1, std::memory_order_relaxed);
    }
    audit_session(session,
                  ocudu::ran_functions::audit_event::control,
                  accepted,
                  control.ran_function,
                  control.control_id,
                  accepted ? 0 : static_cast<uint16_t>(result.cause),
                  accepted ? std::string("applied") : result.detail,
                  control.target,
                  result.applied_time);
    count_control(session, control.ran_function, accepted, result.applied_time);
    if (accepted && !control.request_ack) {
      return;
    }
    e3ap_control_response outcome;
    outcome.request_id              = control.pdu_id;
    outcome.dapp_identifier         = session.dapp_id;
    outcome.ran_function_identifier = control.ran_function;
    outcome.control_identifier      = control.control_id;
    outcome.response_code           = accepted ? e3ap_response_code::positive : e3ap_response_code::negative;
    if (!accepted) {
      outcome.cause  = result.cause;
      outcome.detail = bounded_detail(std::move(result.detail));
    }
    if (session.grants(e3ap_capability::radio_time)) {
      outcome.applied_time = result.applied_time;
    }
    const auto fail = [&](e3ap_cause cause, const char* detail) {
      if (accepted) {
        control_failures.fetch_add(1, std::memory_order_relaxed);
        outcome.cause  = cause;
        outcome.detail = detail;
      }
      // A failed operation keeps its own cause and text; only its outcome could not be carried.
      outcome.response_code = e3ap_response_code::negative;
      outcome.control_outcome.clear();
      if (send_reply(association, session, control.pdu_id, outcome)) {
        control_responses_sent.fetch_add(1, std::memory_order_relaxed);
      }
    };
    if (result.outcome.empty()) {
      if (send_reply(association, session, control.pdu_id, outcome)) {
        control_responses_sent.fetch_add(1, std::memory_order_relaxed);
      }
      return;
    }
    const auto fragments = e3ap_codec::fragment(result.outcome, fragment_bytes_for(session));
    if (fragments.size() > 1 && !session.grants(e3ap_capability::fragmentation)) {
      return fail(e3ap_cause::payload_too_large,
                  "the outcome exceeds one message and the fragmentation capability was not negotiated");
    }
    if (fragments.size() > 65536 || association.queue_capacity_remaining() < fragments.size()) {
      return fail(e3ap_cause::transport_overrun, "outbound queue cannot hold the control outcome");
    }
    for (std::size_t index = 0; index != fragments.size(); ++index) {
      outcome.control_outcome.assign(fragments[index].begin(), fragments[index].end());
      outcome.fragment_index = static_cast<uint16_t>(index);
      outcome.fragment_count = static_cast<uint32_t>(fragments.size());
      outcome.payload_bytes  = static_cast<uint32_t>(result.outcome.size());
      send_reply(association, session, control.pdu_id, outcome);
    }
    control_responses_sent.fetch_add(1, std::memory_order_relaxed);
  }

  /// Hands the functions their tick and answers the controls they complete.
  void poll_functions(std::vector<sctp_association*>& associations) noexcept
  {
    struct completer final : e3_control_completer {
      completer(implementation& owner_, std::vector<sctp_association*>& associations_) :
        owner(owner_), associations(associations_)
      {
      }
      void complete(uint64_t token, e3_control_outcome outcome) noexcept override
      {
        const auto found = owner.pending_controls.find(token);
        if (found == owner.pending_controls.end()) {
          return;
        }
        const pending_control control = found->second;
        owner.pending_controls.erase(found);
        for (auto* association : associations) {
          auto* session = owner.session_of(*association);
          if (session != nullptr && session->setup_done && session->association_id == control.association_id &&
              session->dapp_id == control.dapp_id) {
            owner.finish_control(*association, *session, control, std::move(outcome));
            return;
          }
        }
      }
      implementation&                 owner;
      std::vector<sctp_association*>& associations;
    } sink(*this, associations);
    for (const auto& function : functions) {
      function->poll(sink);
    }
  }

  /// The dApp leaves: its state goes with it and nothing is kept for a return. Not answered, as
  /// the dApp does not wait for one.
  void handle_release(sctp_association&           association,
                      dapp_session&               session,
                      uint32_t                    pdu_id,
                      const e3ap_release_message& release) noexcept
  {
    if (!session.setup_done || release.dapp_identifier != session.dapp_id) {
      refuse(association, session, pdu_id, e3ap_cause::invalid_request, "dApp identifier mismatch");
    } else {
      for (auto& item : session.subscriptions) {
        remove_subscription(session, item.second);
      }
      session.subscriptions.clear();
      session.released = true;
    }
    association.close();
  }

  // ------------------------------------------------------------------------
  // Publication draining
  // ------------------------------------------------------------------------

  /// Reserves enough queue slots for one maximum-size object plus procedures.
  std::size_t required_headroom() const noexcept
  {
    return static_cast<std::size_t>((config.maximum_payload_bytes + config.fragment_bytes - 1) /
                                    config.fragment_bytes) +
           8;
  }

  void drain(sctp_association& association, dapp_session& session) noexcept
  {
    for (auto& item : session.subscriptions) {
      if (!drain_subscription(association, session, item.second)) {
        return;
      }
    }
  }

  /// The association of one subscription, as the RAN function that serves it sees it.
  struct subscription_sink final : e3_indication_sink {
    subscription_sink(implementation&     owner_,
                      sctp_association&   association_,
                      dapp_session&       session_,
                      subscription_state& subscription_) :
      owner(owner_), association(association_), session(session_), subscription(subscription_)
    {
    }

    bool ready() const noexcept override { return association.queue_capacity_remaining() >= owner.required_headroom(); }
    bool send(const e3_indication& indication) noexcept override
    {
      return owner.send_indication(association, session, subscription, indication);
    }
    void count_filtered() noexcept override { owner.indications_filtered.fetch_add(1, std::memory_order_relaxed); }
    void count_dropped() noexcept override
    {
      owner.indications_dropped.fetch_add(1, std::memory_order_relaxed);
      if (subscription.counter) {
        subscription.counter->count_dropped();
      }
    }

    implementation&     owner;
    sctp_association&   association;
    dapp_session&       session;
    subscription_state& subscription;
  };

  /// False when the association has no room left for more.
  bool
  drain_subscription(sctp_association& association, dapp_session& session, subscription_state& subscription) noexcept
  {
    subscription_sink sink(*this, association, session, subscription);
    return subscription.handle->drain(sink);
  }

  /// Sends one encoded service-model payload as an indication, in fragments when the peer takes them.
  bool send_indication(sctp_association&    association,
                       dapp_session&        session,
                       subscription_state&  subscription,
                       const e3_indication& indication) noexcept
  {
    // Numbered before anything can drop it: a number that the dApp does not see is an indication that it lost.
    uint64_t sequence = 0;
    try {
      sequence = subscription.take_sequence(indication.telemetry_id);
    } catch (...) {
      count_indication_dropped(subscription);
      return false;
    }
    if (indication.payload.size() > config.maximum_payload_bytes) {
      count_indication_dropped(subscription);
      return false;
    }
    // Without the fragmentation capability a peer takes whole payloads of at most 32 KiB.
    if (!session.grants(e3ap_capability::fragmentation) &&
        indication.payload.size() >
            std::min<std::size_t>(e3ap_asn1_codec::maximum_payload_bytes, whole_payload_bytes)) {
      indications_not_representable.fetch_add(1, std::memory_order_relaxed);
      count_indication_dropped(subscription);
      return false;
    }
    const auto fragments = e3ap_codec::fragment(indication.payload, fragment_bytes_for(session));
    if (fragments.empty() || fragments.size() > 65536 || association.queue_capacity_remaining() < fragments.size()) {
      count_indication_dropped(subscription);
      return false;
    }
    e3ap_indication_message message;
    message.dapp_identifier         = session.dapp_id;
    message.ran_function_identifier = subscription.ran_function;
    if (session.shared_grammar()) {
      message.subscription_id      = subscription.subscription_id;
      message.telemetry_identifier = indication.telemetry_id;
      message.sequence             = sequence;
    }
    message.fragment_count = static_cast<uint32_t>(fragments.size());
    message.payload_bytes  = static_cast<uint32_t>(indication.payload.size());
    message.by_reference   = indication.by_reference;
    if (session.grants(e3ap_capability::radio_time)) {
      message.radio_time = indication.radio_time;
    }
    if (message.by_reference) {
      indications_by_reference.fetch_add(1, std::memory_order_relaxed);
    }
    for (std::size_t index = 0; index != fragments.size(); ++index) {
      message.fragment_index = static_cast<uint16_t>(index);
      message.protocol_data.assign(fragments[index].begin(), fragments[index].end());
      if (!send_pdu(association, session, message, e3ap_indication_stream)) {
        count_indication_dropped(subscription);
        return false;
      }
    }
    indications_sent.fetch_add(1, std::memory_order_relaxed);
    if (subscription.counter) {
      subscription.counter->count_sent();
    }
    return true;
  }

  /// Counts an indication that the agent made and could not send, in the agent and in its subscription.
  void count_indication_dropped(subscription_state& subscription) noexcept
  {
    indications_dropped.fetch_add(1, std::memory_order_relaxed);
    if (subscription.counter) {
      subscription.counter->count_dropped();
    }
  }

  e3ap_sctp_server_config                 config;
  std::shared_ptr<e3_connection_registry> connections;
  management::identifier                  ran_instance;
  /// The RAN functions served, fixed at creation. Declared before the transports, whose sessions
  /// hold subscriptions of these functions.
  std::vector<std::shared_ptr<e3_ran_function>> functions;
  /// Features of the shared grammar this agent implements.
  e3ap_capabilities supported_capabilities{base_capabilities};
  /// dAppInstance of each association that presented one.
  std::map<uint64_t, std::array<uint8_t, 16>> live_instances;
  /// Set by stop(): the next timer tick releases every dApp.
  std::atomic<bool>                        stopping{false};
  std::atomic<uint32_t>                    open_sessions{0};
  std::unique_ptr<sctp_association_server> transport;
  std::unique_ptr<zmq_association_server>  zmq_transport;
  std::atomic<uint32_t>                    zmq_pdu_ids{1};
  std::atomic<uint64_t>                    setups_completed{0};
  std::atomic<uint64_t>                    setups_rejected{0};
  std::atomic<uint64_t>                    subscriptions_created{0};
  std::atomic<uint64_t>                    subscriptions_removed{0};
  std::atomic<uint64_t>                    subscriptions_expired{0};
  std::atomic<uint64_t>                    control_requests{0};
  std::atomic<uint64_t>                    control_failures{0};
  std::atomic<uint64_t>                    indications_sent{0};
  std::atomic<uint64_t>                    indications_filtered{0};
  std::atomic<uint64_t>                    indications_dropped{0};
  std::atomic<uint64_t>                    protocol_errors{0};
  std::atomic<uint64_t>                    indications_by_reference{0};
  std::atomic<uint64_t>                    subscriptions_without_data_channel{0};
  std::atomic<uint64_t>                    reports_received{0};
  std::atomic<uint64_t>                    xapp_controls_sent{0};
  std::atomic<uint64_t>                    xapp_controls_dropped{0};
  std::atomic<uint64_t>                    root_grammar_setups_completed{0};
  std::atomic<uint64_t>                    indications_not_representable{0};
  std::atomic<uint64_t>                    protobuf_setups_completed{0};
  std::atomic<uint64_t>                    subscriptions_repeated{0};
  std::atomic<uint64_t>                    subscriptions_modified{0};
  std::atomic<uint64_t>                    sessions_restored{0};
  std::atomic<uint64_t>                    releases_sent{0};
  std::atomic<uint64_t>                    control_responses_sent{0};
  std::atomic<uint64_t>                    control_fragments_discarded{0};
  std::atomic<uint64_t>                    xapp_control_responses_received{0};
  std::atomic<uint64_t>                    xapp_control_responses_unmatched{0};
  std::atomic<uint64_t>                    xapp_controls_unanswered{0};
  std::atomic<uint32_t>                    live_subscriptions{0};
  std::atomic<uint64_t>                    authorization_refusals{0};
  /// The functions as the authority policy sees them, with what of them is protected.
  std::vector<ocudu::ran_functions::served_function> served;
  /// Identity of each association that completed setup.
  std::map<uint64_t, std::string> live_identities;
  /// Sessions that the data channel holds a token or a connection of, by association.
  std::map<uint64_t, dapp_session*> channel_sessions;
  /// Largest payload sent whole to a peer without the fragmentation capability.
  uint32_t whole_payload_bytes{e3ap_maximum_fragment_bytes};
};

// ---------------------------------------------------------------------------
// Carrier callbacks
// ---------------------------------------------------------------------------

void e3ap_sctp_server::on_opened(sctp_association& association)
{
  auto session            = std::make_shared<dapp_session>();
  session->association_id = association.id();
  session->opened_ns      = monotonic_ns();
  session->peer_address   = association.peer_address();
  session->identity       = association.identity();
  if (session->identity.kind == ocudu::ran_functions::identity_kind::none && !session->peer_address.empty()) {
    session->identity.interface = ocudu::ran_functions::control_interface::e3;
    session->identity.kind      = ocudu::ran_functions::identity_kind::address;
    session->identity.address   = session->peer_address;
  }
  try {
    // The row of the identity is listed in the inventory from its first audit record on.
    session->counters = ocudu::ran_functions::function_counter_table::instance().open_peer(
        ocudu::ran_functions::counted_interface::e3, session->identity.key());
  } catch (...) {
    // Without its counters the association still serves; its audit records are still written.
  }
  if (state->config.zmq) {
    session->shared_pdu_ids = &state->zmq_pdu_ids;
    // A ZMQ link speaks the one encoding its configuration names.
    session->wire = state->config.zmq->encoding == e3ap_encoding::protobuf ? wire_format::protobuf : wire_format::aper;
  }
  association.set_context(session);
  state->open_sessions.fetch_add(1, std::memory_order_relaxed);
  state->publish_connection(*session);
}

void e3ap_sctp_server::on_message(sctp_association& association, ocudu::span<const uint8_t> message)
{
  auto* session = state->session_of(association);
  if (session == nullptr) {
    association.close();
    return;
  }
  codec_result<e3ap_pdu> decoded;
  if (session->setup_done || session->wire_bound) {
    decoded = decode_as(session->wire, message);
  } else {
    // The encoding is fixed by the setup request. Until setup completes every enabled encoding is
    // tried, and the one that reads a setup request binds the association for good. A foreign
    // setup can parse as a DIFFERENT procedure of another encoding: successful decoding alone is
    // not negotiation; only a setup can select an encoding.
    const auto&                zmq           = state->config.zmq;
    const bool                 protobuf_link = zmq && zmq->encoding == e3ap_encoding::protobuf;
    std::array<wire_format, 2> formats{};
    std::size_t                count = 0;
    if (!protobuf_link) {
      formats[count++] = wire_format::aper;
    }
    if (protobuf_link || (!zmq && state->config.protobuf)) {
      formats[count++] = wire_format::protobuf;
    }
    std::array<std::pair<wire_format, codec_result<e3ap_pdu>>, 2> setups;
    std::size_t                                                   nof_setups = 0;
    for (std::size_t index = 0; index != count; ++index) {
      auto attempt = decode_as(formats[index], message);
      if (attempt && std::holds_alternative<e3ap_setup_request>(attempt.value->message)) {
        setups[nof_setups++] = {formats[index], std::move(attempt)};
      }
    }
    if (nof_setups > 1) {
      // Short APER can look like a Protobuf setup and the reverse. Both encodings are canonical:
      // only the encoding the peer actually used re-encodes its decoded PDU to the very same bytes.
      std::size_t exact = 0;
      for (std::size_t index = 0; index != nof_setups; ++index) {
        auto encoded = encode_as(setups[index].first, *setups[index].second.value);
        if (encoded && encoded.value->size() == message.size() &&
            std::equal(encoded.value->begin(), encoded.value->end(), message.begin())) {
          if (exact != index) {
            setups[exact] = std::move(setups[index]);
          }
          ++exact;
        }
      }
      if (exact != 1) {
        state->protocol_errors.fetch_add(1, std::memory_order_relaxed);
        association.close();
        return;
      }
      nof_setups = 1;
    }
    if (nof_setups == 1) {
      session->wire       = setups[0].first;
      session->wire_bound = true;
      decoded             = std::move(setups[0].second);
    } else {
      // Not a setup request: whatever it is, it is refused (setupRequired), and the refusal is of
      // use only in the encoding the peer wrote. That is the one encoding the message reads in or,
      // when it reads in both, the one that writes it back to the same bytes. Nothing is bound by
      // it; when the bytes do not tell, the encoding of the last answer is kept.
      std::array<std::pair<wire_format, codec_result<e3ap_pdu>>, 2> readings;
      std::size_t                                                   nof_readings = 0;
      std::size_t                                                   nof_exact    = 0;
      std::size_t                                                   exact        = 0;
      for (std::size_t index = 0; index != count; ++index) {
        auto attempt = decode_as(formats[index], message);
        if (!attempt) {
          continue;
        }
        auto encoded = encode_as(formats[index], *attempt.value);
        if (encoded && encoded.value->size() == message.size() &&
            std::equal(encoded.value->begin(), encoded.value->end(), message.begin())) {
          exact = nof_readings;
          ++nof_exact;
        }
        readings[nof_readings++] = {formats[index], std::move(attempt)};
      }
      if (nof_readings == 1 || nof_exact == 1) {
        auto& reading = readings[nof_readings == 1 ? 0 : exact];
        session->wire = reading.first;
        decoded       = std::move(reading.second);
      } else {
        decoded = decode_as(session->wire, message);
      }
    }
  }
  if (!decoded) {
    state->protocol_errors.fetch_add(1, std::memory_order_relaxed);
    // A malformed PDU leaves the peer state untrusted; the peer reconnects.
    state->refuse(association, *session, 1, e3ap_cause::protocol_error, "malformed E3-PDU: " + decoded.detail);
    association.close();
    return;
  }
  const uint32_t pdu_id = decoded.value->id;
  std::visit(
      [&](auto& body) {
        using body_type = std::decay_t<decltype(body)>;
        if constexpr (std::is_same_v<body_type, e3ap_setup_request>) {
          session->peer_timestamps = decoded.value->timestamp_ns.has_value();
          state->handle_setup(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_subscription_request>) {
          state->handle_subscription(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_subscription_modification>) {
          state->handle_subscription_modification(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_subscription_delete>) {
          state->handle_subscription_delete(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_dapp_control_action>) {
          state->handle_control(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_release_message>) {
          state->handle_release(association, *session, pdu_id, body);
        } else if constexpr (std::is_same_v<body_type, e3ap_dapp_report>) {
          // A report is not answered; one that cannot be taken is refused, so the dApp learns why.
          if (!session->setup_done) {
            state->refuse(association, *session, pdu_id, e3ap_cause::setup_required, "complete E3 setup first");
          } else if (body.dapp_identifier != session->dapp_id) {
            state->refuse(association, *session, pdu_id, e3ap_cause::invalid_request, "dApp identifier mismatch");
          } else {
            state->handle_report(*session, pdu_id, decoded.value->timestamp_ns, body);
          }
        } else if constexpr (std::is_same_v<body_type, e3ap_control_response>) {
          if (session->setup_done && body.dapp_identifier == session->dapp_id) {
            state->handle_xapp_control_response(*session, body);
          } else {
            state->protocol_errors.fetch_add(1, std::memory_order_relaxed);
          }
        } else if constexpr (std::is_same_v<body_type, e3ap_message_ack>) {
          // Deprecated in the shared grammar; a peer that still sends one is not answered.
        } else {
          state->protocol_errors.fetch_add(1, std::memory_order_relaxed);
          state->refuse(association, *session, pdu_id, e3ap_cause::protocol_error, "message is not valid from a dApp");
        }
      },
      decoded.value->message);
}

void e3ap_sctp_server::on_refused(const ran_functions::peer_identity& peer,
                                  const std::string&                  reason,
                                  ran_functions::audit_refusal        kind)
{
  try {
    ocudu::ran_functions::audit_record record;
    record.event     = ocudu::ran_functions::audit_event::association_refused;
    record.interface = ocudu::ran_functions::control_interface::e3;
    record.refusal   = kind;
    ocudu::ran_functions::audit_record::set_text(record.peer, peer.describe());
    ocudu::ran_functions::audit_record::set_text(record.detail, reason);
    auto counters = ocudu::ran_functions::function_counter_table::instance().open_peer(
        ocudu::ran_functions::counted_interface::e3, peer.key());
    ocudu::ran_functions::audit_log::instance().record_for(counters.get(), record);
  } catch (...) {
    // The refusal stands whether or not it is recorded.
  }
}

void e3ap_sctp_server::on_closed(sctp_association& association)
{
  auto* session = state->session_of(association);
  if (session == nullptr) {
    return;
  }
  state->open_sessions.fetch_sub(1, std::memory_order_relaxed);
  state->live_instances.erase(session->association_id);
  state->live_identities.erase(session->association_id);
  if (session->setup_done) {
    state->audit_session(*session,
                         ocudu::ran_functions::audit_event::association_down,
                         true,
                         0,
                         0,
                         0,
                         session->released ? "released" : "closed");
  }
  state->drop_queued_xapp_controls(*session);
  state->abandon_awaited_xapp_answers(*session);
  // A dApp that vanished without a release keeps its identifiers for a while under its instance,
  // so that its return is the same dApp to everything that refers to it.
  const bool keep = session->setup_done && !session->released && session->dapp_instance &&
                    state->config.restore_grace.count() > 0 && !state->stopping.load(std::memory_order_relaxed);
  if (keep) {
    try {
      state->park(*session);
    } catch (...) {
      session->dapp_instance.reset();
    }
  }
  for (auto& item : session->subscriptions) {
    state->remove_subscription(*session, item.second);
  }
  session->subscriptions.clear();
  if (session->setup_done) {
    // What the controls of the dApp put in force beyond a subscription goes with its association.
    const e3_peer peer = state->peer_of(*session);
    for (const auto& function : state->functions) {
      function->on_peer_closed(peer);
    }
  }
  if (session->setup_done && !(keep && session->dapp_instance)) {
    state->release_dapp_id(*session);
  }
  state->channel_sessions.erase(session->association_id);
  if (state->channel != nullptr) {
    state->channel->close_peer(session->association_id);
  }
  if (state->connections) {
    state->connections->erase(session->association_id);
  }
}

void e3ap_sctp_server::on_timer(std::vector<sctp_association*>& associations)
{
  const uint64_t now = monotonic_ns();
  const uint64_t setup_ns =
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(state->config.setup_timeout).count());
  state->expire_parked();
  if (state->channel != nullptr && now - state->channel_serviced_ns >= data_channel_timeout_check_ns) {
    // The timeouts of the data channel. Its input wakes the worker through the event descriptor, so the timer
    // need not look at it at every tick.
    state->channel_serviced_ns = now;
    state->channel->service();
  }
  const bool stopping   = state->stopping.load(std::memory_order_relaxed);
  auto       superseded = std::move(state->superseded);
  state->superseded.clear();
  for (auto* association : associations) {
    auto* session = state->session_of(*association);
    if (session == nullptr) {
      continue;
    }
    if (stopping) {
      state->release_and_close(*association, *session);
      continue;
    }
    if (std::find(superseded.begin(), superseded.end(), session->association_id) != superseded.end()) {
      // Its dApp is back on another association: this one is dead weight, and nothing is kept of it.
      session->released = true;
      association->close();
      continue;
    }
    if (!session->setup_done) {
      if (setup_ns != 0 && now - session->opened_ns > setup_ns) {
        association->close();
      }
      continue;
    }
    // A stalled control reassembly must not be pinned forever by keepalives
    // that defeat the idle timer; drop it after the timeout and let the peer retry.
    const uint64_t assembly_timeout_ns = state->control_assembly_timeout_ns();
    if (session->control && now - session->control->started_ns > assembly_timeout_ns) {
      session->control.reset();
    }
    if (session->refused && now - session->refused->refused_ns > assembly_timeout_ns) {
      session->refused.reset();
    }
    state->expire_subscriptions(*session);
    state->drain(*association, *session);
  }
  if (!stopping) {
    state->poll_functions(associations);
  }
  state->flush_xapp_controls(associations, !stopping);
}

std::chrono::microseconds e3ap_sctp_server::wanted_timer_interval() noexcept
{
  for (const auto& function : state->functions) {
    if (function->has_deferred_controls()) {
      return state->config.deferred_control_interval;
    }
  }
  // Something may be waiting in the store for a subscriber: drain at the indication interval.
  if (state->live_subscriptions.load(std::memory_order_relaxed) != 0) {
    return state->config.indication_interval;
  }
  return std::chrono::microseconds(0);
}

int e3ap_sctp_server::event_descriptor() noexcept
{
  return state->channel != nullptr ? state->channel->event_descriptor() : -1;
}

void e3ap_sctp_server::on_event()
{
  if (state->channel != nullptr) {
    state->channel->service();
  }
}

bool e3ap_sctp_server::retain_idle_association(sctp_association& association) noexcept
{
  auto* session = state->session_of(association);
  if (session == nullptr || !session->setup_done) {
    return false;
  }
  state->expire_subscriptions(*session);
  if (!session->subscriptions.empty()) {
    return true;
  }
  // The transport closes this association for being idle: say so first.
  state->release_and_close(association, *session);
  return false;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

e3ap_sctp_server::e3ap_sctp_server(std::unique_ptr<implementation> state_) : state(std::move(state_)) {}

e3ap_sctp_server_create_result e3ap_sctp_server::create(management_service*                     management,
                                                        std::shared_ptr<portable_data_store>    store,
                                                        e3ap_sctp_server_config                 config,
                                                        std::shared_ptr<e3_connection_registry> connections) noexcept
{
  if (!store) {
    return {nullptr, "E3AP SCTP server requires the portable data store"};
  }
  if (config.fragment_bytes == 0 || config.fragment_bytes > e3ap_maximum_fragment_bytes ||
      config.maximum_payload_bytes == 0 || config.maximum_payload_bytes > e3ap_maximum_payload_bytes ||
      config.maximum_subscriptions_per_dapp == 0 || config.maximum_subscriptions_per_dapp > 1024 ||
      config.lease_us == 0 || config.queue_depth_chunks == 0 || config.queue_depth_chunks > 1024 ||
      config.ran_identifier.empty() || config.ran_identifier.size() > 64 || config.setup_timeout.count() < 0 ||
      config.shared_region_rows == 0 || config.maximum_shared_region_bytes == 0 ||
      config.maximum_shared_region_bytes > 1024ULL * 1024 * 1024 || config.shared_region_row_retention.count() < 0 ||
      config.shared_region_row_retention > std::chrono::seconds(1) || config.maximum_shared_regions_per_dapp == 0 ||
      config.maximum_shared_region_bytes_per_dapp == 0 || config.identifier_quarantine.count() < 0 ||
      config.restore_grace.count() < 0 || config.control_assembly_timeout.count() <= 0) {
    return {nullptr, "invalid E3AP SCTP server bounds"};
  }
  try {
    if (config.streams.empty()) {
      config.streams = default_telemetry_streams();
    }
    config.transport.payload_protocol_id = e3ap_payload_protocol_id;
    config.transport.nof_streams         = std::max<uint16_t>(config.transport.nof_streams, 2);
    config.transport.maximum_message_bytes =
        std::max<std::size_t>(config.transport.maximum_message_bytes, e3ap_asn1_codec::maximum_pdu_bytes);
    uint32_t whole_payload_bytes = e3ap_maximum_fragment_bytes;
    if (config.transport.dtls) {
      // A DTLS association carries messages of at most sctp_dtls_maximum_message_bytes: fragments and whole payloads
      // leave room for the E3AP envelope.
      config.fragment_bytes = std::min(config.fragment_bytes, e3ap_dtls_fragment_bytes);
      whole_payload_bytes   = e3ap_dtls_fragment_bytes;
      // The queue holds one object of the largest size in the smaller fragments.
      config.transport.maximum_queued_messages = std::max<std::size_t>(
          config.transport.maximum_queued_messages,
          (config.maximum_payload_bytes + config.fragment_bytes - 1) / config.fragment_bytes + 64);
    }

    auto state                 = std::make_unique<implementation>(std::move(config), std::move(connections));
    state->whole_payload_bytes = whole_payload_bytes;
    const uint64_t seed        = monotonic_ns();
    std::memcpy(state->ran_instance.bytes.data(), "OCUDUE3A", 8);
    std::memcpy(state->ran_instance.bytes.data() + 8, &seed, sizeof(seed));
    {
      telemetry_function_config telemetry;
      telemetry.ran_function_id       = state->config.ran_function_ids.telemetry;
      telemetry.streams               = state->config.streams;
      telemetry.cell_ids              = state->config.cell_ids;
      telemetry.maximum_payload_bytes = state->config.maximum_payload_bytes;
      telemetry.maximum_subscriptions = state->config.maximum_subscriptions_per_dapp;
      telemetry.queue_depth_chunks    = state->config.queue_depth_chunks;
      telemetry.lease_us              = state->config.lease_us;
      telemetry.slot_control          = state->config.slot_control;
      state->functions.push_back(create_telemetry_function(store, std::move(telemetry)));
    }
    // Every function is served under an identifier of its own, whatever the configuration says.
    const auto add_function = [&state](std::shared_ptr<e3_ran_function> function) {
      const uint16_t id = function->definition().ran_function_identifier;
      if (id == 0 || state->function_of(id) != nullptr) {
        return false;
      }
      state->functions.push_back(std::move(function));
      return true;
    };
    static constexpr const char* identifier_clash = "a RAN function identifier is zero or served twice";
    if (state->functions.front()->definition().ran_function_identifier == 0) {
      return {nullptr, identifier_clash};
    }
    if (management != nullptr &&
        !add_function(create_management_function(*management, state->config.ran_function_ids.management))) {
      return {nullptr, identifier_clash};
    }
    if (state->config.ran_events && (state->config.seams || state->config.slot_control)) {
      ran_events_function_config events;
      events.ran_function_id = state->config.ran_function_ids.ran_events;
      events.seams           = state->config.seams;
      events.slot_control    = state->config.slot_control;
      events.cell_ids        = state->config.cell_ids;
      events.message_copy    = state->config.ran_events_message_copy;
      if (!add_function(create_ran_events_function(std::move(events)))) {
        return {nullptr, identifier_clash};
      }
    }
    if ((state->config.rc_control.enabled || state->config.rc_control.reports != nullptr) &&
        !add_function(create_rc_function(
            state->config.slot_control, state->config.rc_control, state->config.ran_function_ids.rc))) {
      return {nullptr, identifier_clash};
    }
    if (state->config.isac.enabled) {
      isac_function_config isac;
      isac.ran_function_id       = state->config.ran_function_ids.isac;
      isac.isac                  = state->config.isac;
      isac.maximum_payload_bytes = state->config.maximum_payload_bytes;
      isac.maximum_subscriptions = state->config.maximum_subscriptions_per_dapp;
      isac.queue_depth_chunks    = state->config.queue_depth_chunks;
      isac.lease_us              = state->config.lease_us;
      isac.slot_control          = state->config.slot_control;
      // The compatibility function has the configuration of E3SM-ISAC and its own identifier.
      isac_function_config spectrum = isac;
      spectrum.ran_function_id      = state->config.ran_function_ids.spectrum;
      if (!add_function(create_isac_function(store, std::move(isac)))) {
        return {nullptr, identifier_clash};
      }
      if (state->config.spectrum_compatibility && !add_function(create_spectrum_function(store, std::move(spectrum)))) {
        return {nullptr, identifier_clash};
      }
    } else if (state->config.spectrum_compatibility) {
      return {nullptr, "the Spectrum compatibility function needs E3SM-ISAC (isac)"};
    }
    for (const auto& function : state->config.ran_functions) {
      if (function == nullptr || !add_function(function)) {
        return {nullptr, "an additional RAN function is missing or repeats an identifier"};
      }
    }
    if (state->config.slot_control) {
      state->supported_capabilities.set(e3ap_capability::radio_time);
    }
    if (state->config.data_channel_enabled) {
      auto channel_config       = state->config.data_channel;
      channel_config.on_refused = [owner = state.get()](uint64_t association_id, const char* reason) {
        const auto found = owner->channel_sessions.find(association_id);
        if (found != owner->channel_sessions.end()) {
          owner->audit_session(*found->second,
                               ocudu::ran_functions::audit_event::data_channel_refused,
                               false,
                               0,
                               0,
                               0,
                               reason,
                               std::nullopt,
                               std::nullopt,
                               ocudu::ran_functions::audit_refusal::data_channel);
        }
      };
      auto channel = e3_data_channel::create(std::move(channel_config));
      if (!channel.first) {
        return {nullptr, "E3 data channel: " + channel.second};
      }
      state->channel = std::move(channel.first);
      state->supported_capabilities.set(e3ap_capability::data_channel);
      state->supported_capabilities.set(e3ap_capability::by_reference);
    }
    // What of the functions the authority policy protects: the management function is the operator's, and the message
    // copies carry UE identities and NAS messages.
    for (const auto& function : state->functions) {
      ocudu::ran_functions::served_function item;
      item.id   = function->definition().ran_function_identifier;
      item.name = function->definition().ran_function_name;
      if (item.id == state->config.ran_function_ids.management) {
        item.operator_only = true;
      }
      if (item.id == state->config.ran_function_ids.ran_events) {
        item.protected_telemetry.push_back(static_cast<uint16_t>(ran_events_stream::msg_copy));
      }
      if (item.id == state->config.ran_function_ids.rc) {
        // E2SM-RC REPORT style 1, Message Copy.
        item.protected_telemetry.push_back(1);
      }
      state->served.push_back(std::move(item));
    }
    auto server = std::unique_ptr<e3ap_sctp_server>(new e3ap_sctp_server(std::move(state)));
    if (server->state->config.zmq) {
      auto zmq = zmq_association_server::create(*server, *server->state->config.zmq);
      if (!zmq) {
        return {nullptr, std::move(zmq.detail)};
      }
      server->state->zmq_transport = std::move(zmq.server);
      return {std::move(server), {}};
    }
    // Draining waits until the association's queue has room for one object of the largest size in
    // fragments. A queue that can never have that room would deliver no indication at all.
    if (server->state->required_headroom() > server->state->config.transport.maximum_queued_messages) {
      return {nullptr,
              "E3AP outbound queue (" + std::to_string(server->state->config.transport.maximum_queued_messages) +
                  " messages) cannot hold one object of maximum_payload_bytes in fragments of fragment_bytes (" +
                  std::to_string(server->state->required_headroom()) + " messages)"};
    }
    auto transport = sctp_association_server::create(*server, server->state->config.transport);
    if (!transport) {
      return {nullptr, std::move(transport.detail)};
    }
    server->state->transport = std::move(transport.server);
    return {std::move(server), {}};
  } catch (const std::exception& exception) {
    return {nullptr, exception.what()};
  } catch (...) {
    return {nullptr, "unknown E3AP SCTP server construction failure"};
  }
}

e3ap_sctp_server::~e3ap_sctp_server()
{
  stop();
}

void e3ap_sctp_server::stop() noexcept
{
  if (state == nullptr) {
    return;
  }
  // Every dApp is told that the RAN ends its session before the link goes down. The release is
  // sent from the carrier thread at its next timer tick; this waits, briefly and boundedly, for
  // the associations to flush and close.
  if (!state->stopping.exchange(true) && (state->transport != nullptr || state->zmq_transport != nullptr)) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (state->open_sessions.load(std::memory_order_relaxed) != 0 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  if (state->transport != nullptr) {
    state->transport->stop();
  }
  if (state->zmq_transport != nullptr) {
    state->zmq_transport->stop();
  }
  // The worker has ended: nothing serves the data channel any more.
  if (state->channel != nullptr) {
    state->channel->stop();
  }
}

uint16_t e3ap_sctp_server::port() const noexcept
{
  return state != nullptr && state->transport != nullptr ? state->transport->port() : 0;
}

e3ap_sctp_server_metrics e3ap_sctp_server::metrics() const noexcept
{
  e3ap_sctp_server_metrics result;
  if (state == nullptr) {
    return result;
  }
  if (state->transport != nullptr) {
    result.transport = state->transport->metrics();
  }
  if (state->zmq_transport != nullptr) {
    result.transport = state->zmq_transport->metrics();
  }
  result.setups_completed                   = state->setups_completed.load(std::memory_order_relaxed);
  result.authorization_refusals             = state->authorization_refusals.load(std::memory_order_relaxed);
  result.setups_rejected                    = state->setups_rejected.load(std::memory_order_relaxed);
  result.subscriptions_created              = state->subscriptions_created.load(std::memory_order_relaxed);
  result.subscriptions_removed              = state->subscriptions_removed.load(std::memory_order_relaxed);
  result.subscriptions_expired              = state->subscriptions_expired.load(std::memory_order_relaxed);
  result.control_requests                   = state->control_requests.load(std::memory_order_relaxed);
  result.control_failures                   = state->control_failures.load(std::memory_order_relaxed);
  result.indications_sent                   = state->indications_sent.load(std::memory_order_relaxed);
  result.indications_filtered               = state->indications_filtered.load(std::memory_order_relaxed);
  result.indications_dropped                = state->indications_dropped.load(std::memory_order_relaxed);
  result.protocol_errors                    = state->protocol_errors.load(std::memory_order_relaxed);
  result.live_subscriptions                 = state->live_subscriptions.load(std::memory_order_relaxed);
  result.indications_by_reference           = state->indications_by_reference.load(std::memory_order_relaxed);
  result.subscriptions_without_data_channel = state->subscriptions_without_data_channel.load(std::memory_order_relaxed);
  result.shared_regions                     = state->regions.account->regions.load(std::memory_order_relaxed);
  result.shared_region_bytes                = state->regions.account->bytes.load(std::memory_order_relaxed);
  if (state->channel != nullptr) {
    result.data_channel = state->channel->metrics();
  }
  result.reports_received                 = state->reports_received.load(std::memory_order_relaxed);
  result.xapp_controls_sent               = state->xapp_controls_sent.load(std::memory_order_relaxed);
  result.xapp_controls_dropped            = state->xapp_controls_dropped.load(std::memory_order_relaxed);
  result.root_grammar_setups_completed    = state->root_grammar_setups_completed.load(std::memory_order_relaxed);
  result.indications_not_representable    = state->indications_not_representable.load(std::memory_order_relaxed);
  result.protobuf_setups_completed        = state->protobuf_setups_completed.load(std::memory_order_relaxed);
  result.subscriptions_repeated           = state->subscriptions_repeated.load(std::memory_order_relaxed);
  result.subscriptions_modified           = state->subscriptions_modified.load(std::memory_order_relaxed);
  result.sessions_restored                = state->sessions_restored.load(std::memory_order_relaxed);
  result.releases_sent                    = state->releases_sent.load(std::memory_order_relaxed);
  result.control_responses_sent           = state->control_responses_sent.load(std::memory_order_relaxed);
  result.control_fragments_discarded      = state->control_fragments_discarded.load(std::memory_order_relaxed);
  result.xapp_control_responses_received  = state->xapp_control_responses_received.load(std::memory_order_relaxed);
  result.xapp_control_responses_unmatched = state->xapp_control_responses_unmatched.load(std::memory_order_relaxed);
  result.xapp_controls_unanswered         = state->xapp_controls_unanswered.load(std::memory_order_relaxed);
  return result;
}

bool e3ap_sctp_server::set_dapp_report_handler(std::function<void(const e3ap_dapp_report_event&)> handler) noexcept
{
  if (state == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state->cross_thread_mutex);
  // A second consumer would silently take the reports of the first one.
  if (handler and state->report_handler) {
    return false;
  }
  state->report_handler = std::move(handler);
  return true;
}

bool e3ap_sctp_server::set_xapp_control_response_handler(
    std::function<void(const e3ap_xapp_control_response_event&)> handler) noexcept
{
  if (state == nullptr) {
    return false;
  }
  implementation::xapp_response_handler_ptr shared;
  try {
    if (handler) {
      shared = std::make_shared<const std::function<void(const e3ap_xapp_control_response_event&)>>(std::move(handler));
    }
  } catch (...) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state->cross_thread_mutex);
  // A second consumer would silently take the answers that the first one waits for.
  if (shared and state->xapp_response_handler) {
    return false;
  }
  state->xapp_response_handler = std::move(shared);
  return true;
}

std::vector<e3ap_dapp_report_event> e3ap_sctp_server::recent_reports() const noexcept
{
  std::vector<e3ap_dapp_report_event> result;
  if (state == nullptr) {
    return result;
  }
  std::lock_guard<std::mutex> lock(state->cross_thread_mutex);
  result.assign(state->recent_reports.begin(), state->recent_reports.end());
  return result;
}

bool e3ap_sctp_server::send_xapp_control_action(uint16_t             dapp_identifier,
                                                uint16_t             ran_function_identifier,
                                                std::vector<uint8_t> data) noexcept
{
  return send_xapp_control_action(dapp_identifier, ran_function_identifier, std::move(data), 0, std::nullopt);
}

bool e3ap_sctp_server::send_xapp_control_action(uint16_t                dapp_identifier,
                                                uint16_t                ran_function_identifier,
                                                std::vector<uint8_t>    data,
                                                uint64_t                expected_association_id,
                                                std::optional<uint32_t> sequence_identifier,
                                                bool                    request_ack) noexcept
{
  if (state == nullptr) {
    return false;
  }
  e3ap_xapp_control_request request;
  request.dapp_identifier         = dapp_identifier;
  request.ran_function_identifier = ran_function_identifier;
  request.data                    = std::move(data);
  request.expected_association_id = expected_association_id;
  request.sequence_identifier     = sequence_identifier;
  request.request_ack             = request_ack;
  return state->enqueue_xapp_control(std::move(request), true) == e3ap_xapp_control_admission::queued;
}

e3ap_xapp_control_admission e3ap_sctp_server::submit_xapp_control(e3ap_xapp_control_request request) noexcept
{
  if (state == nullptr) {
    return e3ap_xapp_control_admission::dapp_not_connected;
  }
  return state->enqueue_xapp_control(std::move(request), false);
}
