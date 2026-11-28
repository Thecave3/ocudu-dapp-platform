// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/data_channel.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include "ocudu/dapp/e3/sctp_association_server.h"
#include "ocudu/dapp/e3/zmq_association_server.h"
#include "ocudu/dapp/sensing_slots.h"
#include "ocudu/ran_functions/authority.h"
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace ocudu {
class slot_control_plane;
class quiet_reservation_manager;
namespace seams {
class seam_drain_worker;
} // namespace seams
} // namespace ocudu

namespace ocudu::ran_functions {
class slice_policy_service;
} // namespace ocudu::ran_functions

namespace ocudu::dapp::e3 {

class management_service;
class e3_connection_registry;
class e3_ran_function;

/// Parameters of RAN function 15, E3SM-RC.
struct e3ap_rc_control_config {
  /// Cell that the function controls.
  struct cell_config {
    /// DU cell index.
    uint16_t cell{};
    /// RBs of the downlink bandwidth of the cell, to which the PRB ratios apply.
    uint16_t nof_prbs{};
  };

  /// Whether dApps may control the RAN through this function. It is the authority of the function: there is no
  /// per-dApp role yet.
  bool                     enabled{false};
  std::vector<cell_config> cells;
  /// Smallest distance in slots between the slot in which a control arrives and its target.
  unsigned minimum_lead_slots{2};
  /// Core of the slice-level PRB quota of the DU, which the E2 agent and the operator commands also use. When null,
  /// the function creates a core of its own for \c cells: the case of an agent without a DU manager behind it.
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  /// E3 adapter (\c ran_functions::create_e3_core_function) of the core of the REPORT services of E2SM-RC, which the
  /// E2 agent of the CU-CP may also serve. With it the function serves those services, whose RIC Style Types are its
  /// telemetry identifiers, and exists also without \c enabled: its control is then refused for want of authority.
  std::shared_ptr<e3_ran_function> reports;
};

/// Parameters of RAN function 12, E3SM-ISAC.
struct e3ap_isac_config {
  /// What the RAN knows of a cell and of its receive array.
  struct cell_config {
    /// DU cell index.
    uint16_t                cell{};
    std::optional<uint16_t> pci;
    /// Centre of the uplink carrier in hertz. Zero: unknown.
    uint64_t carrier_frequency_hz{};
    uint32_t subcarrier_spacing_hz{};
    /// RBs of the uplink bandwidth.
    uint16_t nof_prbs{};
    uint16_t nof_rx_ports{1};
    /// Distance between the elements of a uniform linear receive array, in wavelengths. Absent: the geometry of the
    /// array is unknown, and the function serves neither angle spectra nor angles of arrival.
    std::optional<float> element_spacing_wavelengths;
    /// Ports 2i and 2i+1 are the two polarisations of element i.
    bool cross_polarised{false};
    /// Point A of the uplink carrier as an NR-ARFCN, and the first RB of the carrier counted from point A, as per
    /// TS 38.331 (absoluteFrequencyPointA, offsetToCarrier). For the Spectrum compatibility function.
    uint32_t ul_point_a_arfcn{0};
    uint16_t ul_offset_to_carrier{0};
    /// One character per slot of the TDD period: D, U or S. Empty for an FDD cell.
    std::string tdd_pattern;
  };

  /// Whether the function is served.
  bool                     enabled{false};
  std::vector<cell_config> cells;
  /// The store receives the uplink resource grids (interface 0x00010001).
  bool spectrum_source{false};
  /// The store receives the SRS channel estimates (interface 0x00010002).
  bool srs_source{false};
  /// Interval between two records of a product when a subscription states none, and the shortest it may ask for.
  std::chrono::microseconds default_interval{100000};
  std::chrono::microseconds hard_floor_interval{0};

  /// Whether dApps may set sensing tasks: quiet windows and the sensing-slot schedule. It is the authority of the
  /// tasks: there is no per-dApp role yet. Needs the slot control plane, and a scheduler that enforces its sensing
  /// state.
  bool tasks_enabled{false};
  /// Smallest distance in slots between the slot in which a task reaches the scheduler and the slot at which the
  /// scheduler takes it up.
  unsigned minimum_lead_slots{2};
  /// Slots between the decision of the scheduler and the uplink slot that it allocates, at most. A task is handed
  /// to the scheduler that many slots before its target, so that no earlier grant falls into a quiet slot.
  unsigned air_lead_slots{8};
  /// Slots over which the muted share of the uplink is counted.
  uint16_t budget_window_slots{100};
  /// Largest share of the uplink RBs of a budget window that the tasks may mute, in thousandths.
  uint16_t maximum_muted_permille{100};
  /// Largest number of RBs that a quiet window may mute in one slot.
  uint16_t maximum_quiet_prbs{16};
  /// Sensing-slot schedule of the configuration, which holds until a task replaces it.
  dapp::sensing_slot_schedule configured_schedule;
  /// Reservation authority of the in-process applications. The sensing tasks product lists its reservations.
  std::shared_ptr<quiet_reservation_manager> reservations;
};

/// \brief Identifiers under which the agent serves its built-in RAN functions.
///
/// They are nonzero and differ from each other. A dApp finds a function by the name that the setup response states,
/// so a deployment may renumber them.
struct e3ap_ran_function_identifiers {
  uint16_t telemetry{e3ap_ran_function_telemetry};
  uint16_t management{e3ap_ran_function_management};
  uint16_t rc{e3ap_ran_function_rc};
  uint16_t ran_events{e3ap_ran_function_ran_events};
  uint16_t isac{e3ap_ran_function_isac};
  uint16_t spectrum{e3ap_ran_function_spectrum};
};

/// [Implementation-defined] Size of the fragments, and largest whole payload, on a DTLS association: an E3AP message
/// that carries one stays within \c sctp_dtls_maximum_message_bytes.
inline constexpr uint32_t e3ap_dtls_fragment_bytes = 8192;

struct e3ap_sctp_server_config {
  /// Transport policy. Port zero binds an ephemeral port (tests); production
  /// deployments set \ref e3ap_default_port or an operator-chosen port.
  sctp_server_config transport;
  /// RAN identifier returned in every setup response.
  std::string ran_identifier{"ocudu-gnb"};
  /// Time a new association may stay connected without completing setup.
  std::chrono::milliseconds setup_timeout{5000};
  /// Store lease requested for each subscription; renewed on every drain.
  uint64_t lease_us{2'000'000};
  /// Maximum reassembled service-model payload accepted or produced.
  uint32_t maximum_payload_bytes{4U * 1024U * 1024U};
  /// Fragment size for outbound indications and control outcomes.
  uint32_t fragment_bytes{e3ap_maximum_fragment_bytes};
  /// Store queue depth (64 KiB chunks) for streams whose objects may reach the
  /// store's maximum object size (PUSCH symbols, Class-C snapshots). Small
  /// record streams use \ref telemetry_queue_depth so each subscription
  /// reserves only what it needs.
  uint32_t queue_depth_chunks{64};
  /// Subscriptions admitted per dApp (association).
  uint32_t maximum_subscriptions_per_dapp{16};
  /// Advertised telemetry streams. Defaults to \ref default_telemetry_streams.
  std::vector<telemetry_stream_record> streams;
  /// Cells advertised for every stream (informational).
  std::vector<uint16_t> cell_ids;
  /// Rows of a shared region. Each row holds one object.
  uint16_t shared_region_rows{8};
  /// Shortest time for which a row keeps the object that a descriptor names (\c leaseExpiryNs). Zero gives no such
  /// guarantee.
  std::chrono::microseconds shared_region_row_retention{1000};
  /// Memory of all shared regions together, separate from portable queue storage.
  uint64_t maximum_shared_region_bytes{128ULL * 1024 * 1024};
  /// Shared regions that one dApp may hold at a time.
  uint32_t maximum_shared_regions_per_dapp{8};
  /// Memory of the shared regions that one dApp may hold at a time.
  uint64_t maximum_shared_region_bytes_per_dapp{64ULL * 1024 * 1024};
  /// Serves the data channel on which dApps of the same host receive the descriptors of their shared regions. Without
  /// it neither \c dataChannel nor \c byReference is granted.
  bool                   data_channel_enabled{true};
  e3_data_channel_config data_channel;
  /// Objects smaller than this stay in band unless the subscriber asks otherwise.
  uint32_t default_minimum_by_reference_bytes{e3ap_maximum_fragment_bytes};
  /// Wire: the shared E3AP grammar (schemas/e3/e3ap-shared-1.0.0.asn1), in APER or in Protobuf
  /// (schemas/e3/protobuf); the encoding is detected per association from its setup request. What a
  /// peer is sent beyond libe3's own messages follows the capabilities its setup request states:
  /// with none, whole payloads of at most 32 KiB and no by-reference rows (indications that do not
  /// fit are counted in \c indications_not_representable).
  ///
  /// Accept Protobuf-encoded peers on the same port.
  bool protobuf{true};
  /// Time that the agent keeps the fragments of a control whose last fragment does not arrive, and time for which it
  /// drops, without an answer, the remaining fragments of a control that it refused.
  std::chrono::milliseconds control_assembly_timeout{10000};
  /// Tick of the agent while a control waits for its outcome (a slot-targeted control waiting for its
  /// slot): the answer leaves within this interval of the outcome, instead of at the next regular
  /// tick of \c transport.timer_period. Used only while such a control is pending.
  std::chrono::microseconds deferred_control_interval{200};
  /// Tick of the agent while a dApp holds a subscription: the longest an object published by the RAN
  /// waits before the agent sends it. Without subscriptions the agent ticks at
  /// \c transport.timer_period, so an idle endpoint costs what it always did.
  std::chrono::microseconds indication_interval{1000};
  /// Time a freed dApp identifier stays unused, so a late message of the dApp that held it cannot
  /// reach the next one. Identifiers that were never used are handed out first.
  std::chrono::seconds identifier_quarantine{60};
  /// Time a dApp that vanished without a release keeps its identifier and its subscription
  /// identifiers, for the same \c dAppInstance to take up again. Zero forgets it at once.
  std::chrono::seconds restore_grace{10};
  /// Slot control plane of the scheduler. With it the agent grants the radioTime capability: indications state
  /// the slot of their data, and RAN functions may serve slot-aligned streams and slot-targeted controls.
  std::shared_ptr<slot_control_plane> slot_control;
  /// Worker that drains the seams of the process, started by its owner. With it or with \c slot_control, and with
  /// \c ran_events, the agent serves RAN function 17 (E3SM-OCUDU-RAN-EVENTS): the seams as event streams and the slot
  /// snapshot as a slot-aligned stream. A seam is armed only while a subscription names it.
  std::shared_ptr<seams::seam_drain_worker> seams;
  bool                                      ran_events{true};
  /// Whether RAN function 17 offers stream \c msg.copy: the RRC, F1AP, NGAP, E1AP and XnAP messages of the CU-CP as
  /// encoded. The copies carry UE identities and NAS messages, so it is off unless the operator enables it.
  bool ran_events_message_copy{false};
  /// RAN function 15 (E3SM-RC): slot-targeted slice PRB quota through the slot mailbox. Needs \c slot_control.
  e3ap_rc_control_config rc_control;
  /// RAN function 12 (E3SM-ISAC): sensing products from the sensing publications of the store.
  e3ap_isac_config isac;
  /// RAN function 1, the Spectrum service model of the OpenAirInterface dApp framework, as a compatibility function
  /// over the sources and tasks of E3SM-ISAC. Needs \c isac with its spectrum source; the controls need its tasks.
  bool spectrum_compatibility{false};
  /// Identifiers of the built-in RAN functions.
  e3ap_ran_function_identifiers ran_function_ids;
  /// RAN functions served in addition to the built-in ones. Their identifiers differ from each other and from the
  /// built-in ones. The agent calls them from its worker thread only.
  std::vector<std::shared_ptr<e3_ran_function>> ran_functions;
  /// \brief Roles of the dApps.
  ///
  /// The agent resolves the role of a dApp at its setup from the identity that the transport proved: the certificate
  /// of a DTLS association, otherwise the address. A dApp without a role is refused with \c authorizationRejected;
  /// a subscription or a control beyond its role likewise. The management function needs the operator role, and the
  /// message copies need an explicit grant. Absent: every dApp holds every function, the management function and the
  /// message copies included; the bypass for tests.
  std::optional<ran_functions::authority_policy> authority;
  /// Delivery by reference writes the objects of each dApp into regions of its own, which no other dApp maps.
  /// Otherwise the subscriptions by reference of a function share its regions.
  bool isolate_regions{false};
  /// When set, serve libe3 peers over libe3's own ZMQ link layer instead of SCTP
  /// (\ref transport is then unused), in the encoding \c zmq->encoding names.
  std::optional<zmq_carrier_config> zmq;
};

/// Default store queue depth per telemetry stream; large-object streams use the
/// server's \c queue_depth_chunks.
uint32_t telemetry_queue_depth(uint16_t telemetry_id, uint32_t large_object_depth) noexcept;

struct e3ap_sctp_server_metrics {
  sctp_server_metrics transport;
  uint64_t            setups_completed{};
  uint64_t            setups_rejected{};
  uint64_t            subscriptions_created{};
  uint64_t            subscriptions_removed{};
  uint64_t            control_requests{};
  uint64_t            control_failures{};
  uint64_t            indications_sent{};
  uint64_t            indications_filtered{};
  uint64_t            indications_dropped{};
  uint64_t            protocol_errors{};
  uint32_t            live_subscriptions{};
  uint64_t            indications_by_reference{};
  uint64_t            reports_received{};
  uint64_t            xapp_controls_sent{};
  uint64_t            xapp_controls_dropped{};
  /// Associations that completed setup without stating capabilities (peers of the root grammar).
  uint64_t root_grammar_setups_completed{};
  /// Indications dropped because the peer did not negotiate what they need (fragmentation for
  /// payloads above 32 KiB, by-reference delivery).
  uint64_t indications_not_representable{};
  /// Associations that completed setup in Protobuf.
  uint64_t protobuf_setups_completed{};
  /// Subscription requests equal to a live subscription, answered with that subscription.
  uint64_t subscriptions_repeated{};
  uint64_t subscriptions_modified{};
  /// Setups of a returning \c dAppInstance that took up its parked identifier.
  uint64_t sessions_restored{};
  /// E3-ReleaseMessage sent before a close the RAN decided (idle, shutdown).
  uint64_t releases_sent{};
  uint64_t control_responses_sent{};
  /// Fragments of a refused control that were dropped without an answer: the control was answered once.
  uint64_t control_fragments_discarded{};
  /// E3-ControlResponse received from dApps for xApp controls that asked for one.
  uint64_t xapp_control_responses_received{};
  /// Of those, the ones that answer no xApp control in flight (a repeated or late answer, a wrong
  /// \c requestId, a further fragment). They reach no handler.
  uint64_t xapp_control_responses_unmatched{};
  /// xApp controls that asked for an answer and got none: the dApp disconnected first, or it owed more
  /// answers than the agent keeps per dApp.
  uint64_t xapp_controls_unanswered{};
  /// Finite-duration subscriptions removed at their monotonic deadline.
  /// Also included in subscriptions_removed.
  uint64_t subscriptions_expired{};
  /// Shared regions that exist, and their memory.
  uint32_t shared_regions{};
  uint64_t shared_region_bytes{};
  /// By-reference subscriptions refused because the dApp had not connected its data channel.
  uint64_t subscriptions_without_data_channel{};
  /// Setups, subscriptions and controls refused with \c authorizationRejected.
  uint64_t                authorization_refusals{};
  e3_data_channel_metrics data_channel;
};

/// One E3-DAppReport received from a dApp, handed to the report handler on the
/// server thread (the handler must not block) and kept in a short ring.
struct e3ap_dapp_report_event {
  uint16_t               dapp_identifier{};
  std::string            dapp_name;
  uint16_t               ran_function_identifier{};
  std::vector<uint8_t>   report_data;
  std::optional<int64_t> timestamp_ns;
  /// libe3 E3-SequenceID of the report (the head of an E2-E3 procedure); the E2SM-DAPP bridge
  /// copies it into the indication header and back onto the xApp control it provokes.
  std::optional<uint32_t> sequence_identifier;
  uint64_t                received_ns{};
  /// Host session identity; pass this when replying to avoid ID reuse races.
  uint64_t association_id{};
};

/// What became of an E3-XAppControlAction the agent took.
enum class e3ap_xapp_control_status : uint8_t {
  /// The dApp answered: \c response is its E3-ControlResponse.
  answered,
  /// The control did not leave: its dApp was gone when the agent came to send it, the message could not be
  /// encoded or queued for it, or the agent stopped.
  not_delivered,
  /// The control left with \c requestAck and the dApp's association closed before the answer.
  dapp_disconnected,
  /// The control left with \c requestAck and the dApp let more than
  /// \ref e3ap_maximum_awaited_xapp_answers later ones go unanswered.
  unanswered
};

/// xApp controls with \c requestAck that one dApp may leave unanswered before the agent gives up on the oldest.
inline constexpr std::size_t e3ap_maximum_awaited_xapp_answers = 64;

/// The end of an E3-XAppControlAction, handed to the handler on the server thread (the handler must not
/// block). A control that carried \c requestAck ends in exactly one event. One that did not ends in an event
/// only when it is not delivered.
struct e3ap_xapp_control_response_event {
  uint16_t dapp_identifier{};
  uint64_t association_id{};
  uint64_t received_ns{};
  /// The dApp's answer when \c status is \c answered, empty otherwise. Of an answer in fragments, the first.
  e3ap_control_response    response;
  e3ap_xapp_control_status status{e3ap_xapp_control_status::answered};
  /// Token the caller gave with the control.
  uint64_t token{};
  /// E3-SequenceID the control travelled with: the caller's, or the one the agent assigned.
  uint32_t sequence_identifier{};
};

/// One E3-XAppControlAction to send.
struct e3ap_xapp_control_request {
  uint16_t             dapp_identifier{};
  uint16_t             ran_function_identifier{};
  std::vector<uint8_t> data;
  /// Association the caller learnt the dApp on (from a report or the registry); zero takes the current one.
  uint64_t expected_association_id{};
  /// E3-SequenceID of the procedure. The wire requires one, so the agent assigns one when it is absent.
  std::optional<uint32_t> sequence_identifier;
  /// Asks the dApp for an E3-ControlResponse.
  bool request_ack{};
  /// Returned in the event that ends the control. The agent does not read it.
  uint64_t token{};
};

/// Answer of the agent to a submitted E3-XAppControlAction.
enum class e3ap_xapp_control_admission : uint8_t {
  /// The control is queued and the agent is woken to send it. Events follow as
  /// \ref e3ap_xapp_control_response_event describes.
  queued,
  /// Empty or oversized payload.
  invalid,
  /// The queue is full.
  overloaded,
  /// No set-up dApp holds the identifier on the expected association, or the agent stopped.
  dapp_not_connected
};

class e3ap_sctp_server;

struct e3ap_sctp_server_create_result {
  std::unique_ptr<e3ap_sctp_server> server;
  std::string                       detail;
  explicit                          operator bool() const noexcept { return server != nullptr; }
};

/// E3AP endpoint (the shared grammar in APER or Protobuf) over SCTP, or libe3's ZMQ link layer, for
/// out-of-process dApps and observers.
///
/// The transport core accepts associations and frames PDUs; this class runs
/// the E3AP procedures (setup, subscription, control, release), forwards
/// management control actions to the shared \ref management_service, and
/// drains admitted portable publications into fragmented indications. The
/// radio path is never entered: producers only see the bounded store.
class e3ap_sctp_server final : private sctp_carrier
{
public:
  static e3ap_sctp_server_create_result create(management_service*                     management,
                                               std::shared_ptr<portable_data_store>    store,
                                               e3ap_sctp_server_config                 config,
                                               std::shared_ptr<e3_connection_registry> connections = {}) noexcept;

  ~e3ap_sctp_server() override;
  e3ap_sctp_server(const e3ap_sctp_server&)            = delete;
  e3ap_sctp_server& operator=(const e3ap_sctp_server&) = delete;

  void                     stop() noexcept;
  uint16_t                 port() const noexcept;
  e3ap_sctp_server_metrics metrics() const noexcept;

  /// Consumer of E3-DAppReport messages (for example an E2SM-DAPP bridge), or none with an empty handler.
  /// Invoked on the server thread. There is one consumer: a handler is refused while another one is set, so that a
  /// second consumer cannot silently take the reports of the first one, which clears its own to give way.
  /// \return False if the handler was refused.
  bool set_dapp_report_handler(std::function<void(const e3ap_dapp_report_event&)> handler) noexcept;
  /// The most recent reports (newest last), bounded to sixteen.
  std::vector<e3ap_dapp_report_event> recent_reports() const noexcept;

  /// Queues an E3-XAppControlAction for the dApp with the given identifier and wakes the agent, which
  /// sends it on the procedure stream. Returns false when the queue is full. Unlike
  /// \ref submit_xapp_control it queues a control for an identifier that no dApp holds; the control is then
  /// counted in \c xapp_controls_dropped and ends in a \c not_delivered event.
  /// Pass a nonzero expected association from discovery/report context to
  /// reject a stale caller before enqueue. Zero resolves the current session.
  bool send_xapp_control_action(uint16_t             dapp_identifier,
                                uint16_t             ran_function_identifier,
                                std::vector<uint8_t> data) noexcept;
  /// \p sequence_identifier is the E2SM-DAPP control header's sequence-id; the wire requires one, so
  /// when it is absent the server assigns a fresh one. With \p request_ack the dApp answers with an
  /// E3-ControlResponse, delivered to the handler of \ref set_xapp_control_response_handler.
  bool send_xapp_control_action(uint16_t                dapp_identifier,
                                uint16_t                ran_function_identifier,
                                std::vector<uint8_t>    data,
                                uint64_t                expected_association_id,
                                std::optional<uint32_t> sequence_identifier = std::nullopt,
                                bool                    request_ack         = false) noexcept;
  /// Takes an E3-XAppControlAction and wakes the agent, which sends it at once. Nothing is queued and no
  /// event follows unless the answer is \c queued. Callable from any thread; it takes one short mutex.
  e3ap_xapp_control_admission submit_xapp_control(e3ap_xapp_control_request request) noexcept;
  /// Consumer of the ends of xApp controls: the dApps' answers, and the controls that could not be delivered
  /// or answered (for example an E2SM-DAPP bridge building the RIC control outcome), or none with an empty
  /// handler. Invoked on the server thread. There is one consumer: a handler is refused while another one is set.
  /// A call that began before the handler was cleared may still be running when this returns.
  /// \return False if the handler was refused.
  bool set_xapp_control_response_handler(std::function<void(const e3ap_xapp_control_response_event&)> handler) noexcept;

private:
  struct implementation;
  explicit e3ap_sctp_server(std::unique_ptr<implementation> state_);

  void                      on_opened(sctp_association& association) override;
  void                      on_refused(const ran_functions::peer_identity& peer,
                                       const std::string&                  reason,
                                       ran_functions::audit_refusal        kind) override;
  void                      on_message(sctp_association& association, ocudu::span<const uint8_t> message) override;
  void                      on_closed(sctp_association& association) override;
  bool                      retain_idle_association(sctp_association& association) noexcept override;
  void                      on_timer(std::vector<sctp_association*>& associations) override;
  std::chrono::microseconds wanted_timer_interval() noexcept override;
  int                       event_descriptor() noexcept override;
  void                      on_event() override;

  std::unique_ptr<implementation> state;
};

} // namespace ocudu::dapp::e3
