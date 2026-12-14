// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/dapp/management/types.h"
#include "ocudu/dapp/runtime/package_signature.h"
#include "ocudu/dapp/runtime/pusch_route_table.h"
#include "ocudu/dapp/sensing_slots.h"
#include "ocudu/dapp/use_cases/v1/srs_isac.h"
#include "ocudu/ran_functions/authority.h"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace ocudu {

class e2sm_dapp_e3_bridge;
class phy_diagnostic_sink;
class scheduler_dapp_hook_provider;
class scheduler_dapp_interference_cache;
class quiet_reservation_manager;
class slot_control_plane;
namespace ran_functions {
class ran_function_core;
class slice_policy_service;
} // namespace ran_functions

namespace llc {
class llc_service;
} // namespace llc
namespace seams {
class seam_drain_worker;
} // namespace seams
class upper_phy_dapp_hook_provider;

namespace dapp {
class instance_manager;
class native_hook_registry;
namespace e3 {
class ran_control_handler;
}
} // namespace dapp

namespace app_services {

/// Thread-safe consumer of already-generated gNB JSON metrics reports; outlives the
/// service that produced it so late reports never touch freed state.
class dapp_metrics_json_sink
{
public:
  virtual ~dapp_metrics_json_sink()                                 = default;
  virtual bool publish_metrics_json(std::string_view json) noexcept = 0;
};

/// Optional nonblocking, thread-safe consumer for host-normalized SRS CIR preview reports.
class dapp_srs_isac_report_sink
{
public:
  virtual ~dapp_srs_isac_report_sink()                                                   = default;
  virtual ocudu_dapp_status_v1 publish(const ocudu_dapp_srs_isac_cir_preview_v1& report) = 0;
};

struct dapp_service_cell_config {
  uint32_t cell_id{};
  uint32_t nof_uplink_producer_shards{};
  uint16_t nof_ul_prbs{};
  /// Uplink carrier center reported on E3 subscription records; zero when unknown.
  uint64_t rf_center_frequency_hz{};
  int64_t  cell_frequency_offset_hz{};
  /// RBs of the downlink carrier, to which the PRB ratios of the slice policies apply.
  uint16_t nof_dl_prbs{};
  /// Physical cell identity.
  uint16_t pci{};
  /// Subcarrier spacing of the uplink grid in hertz.
  uint32_t subcarrier_spacing_hz{};
  /// Receive ports of the cell.
  uint16_t nof_rx_ports{1};
  /// Distance between the elements of the uniform linear receive array in wavelengths. Absent: the geometry of the
  /// array is not configured.
  std::optional<float> array_spacing_wavelengths;
  /// Consecutive receive ports are the two polarisations of one element.
  bool array_cross_polarised{false};
  /// Point A of the uplink carrier as an NR-ARFCN, and the first RB of the carrier counted from point A.
  uint32_t ul_point_a_arfcn{0};
  uint16_t ul_offset_to_carrier{0};
  /// One character per slot of the TDD period: D, U or S. Empty for an FDD cell.
  std::string tdd_pattern;
};

struct dapp_local_e3_config {
  std::string               socket_path;
  std::optional<uid_t>      allowed_uid;
  std::chrono::milliseconds request_timeout{1000};
};

/// DTLS over SCTP with mutual authentication on the E3AP endpoint.
struct dapp_e3ap_dtls_config {
  /// Certificate and private key of the gNB, PEM.
  std::string certificate;
  std::string private_key;
  /// Certificates of the authorities that sign the certificates of the dApps, PEM.
  std::string               ca_certificates;
  std::chrono::milliseconds handshake_timeout{5000};
};

/// Whether dApps that subscribe by reference hold shared regions of their own.
enum class dapp_region_isolation { automatic, on, off };

/// Security of the E3AP endpoint.
struct dapp_e3ap_security_config {
  /// DTLS with mutual authentication. Absent: plain SCTP, and the identity of a dApp is its address.
  std::optional<dapp_e3ap_dtls_config> dtls;
  /// Roles of the dApps and their bindings. Without roles every dApp has the default role: every function except the
  /// management function, and every telemetry except the message copies.
  ran_functions::authority_config authority;
  /// Turns the roles off: every dApp holds every function, the management function and the message copies included.
  /// For tests only.
  bool bypass{false};
  /// Per-dApp shared regions. Automatic: on when roles are configured.
  dapp_region_isolation isolate_regions{dapp_region_isolation::automatic};
};

/// E3AP-OCUDU-V1 endpoint over SCTP for out-of-process dApps and observers.
struct dapp_e3ap_sctp_config {
  std::string               bind_address{"127.0.0.1"};
  uint16_t                  port{36423};
  std::vector<std::string>  allowed_peers;
  uint32_t                  maximum_associations{8};
  std::chrono::milliseconds idle_timeout{30000};
  std::chrono::milliseconds setup_timeout{5000};
  uint32_t                  maximum_subscriptions_per_dapp{16};
  /// RAN identifier returned in setup responses; defaults to the gNB name.
  std::string ran_identifier{"ocudu-gnb"};
  /// Serve RAN function 17 (E3SM-OCUDU-RAN-EVENTS): the RAN seams and the slot snapshot.
  bool ran_events{true};
  /// Period at which the seam drain worker hands the records of the armed seams to RAN function 17.
  std::chrono::microseconds seam_poll_period{1000};
  /// Longest an object published by the RAN waits in the E3 agent before it is sent to a subscribed dApp.
  std::chrono::microseconds indication_period{1000};
  /// Serve RAN function 13 (E3SM-LLC): the REPORT services of O-RAN E2SM-LLC for subscribed dApps.
  bool llc{true};
  /// Accept the controls of RAN function 13: dApps may take DL logical channels from the scheduler of the DU. It is
  /// the authority of the function.
  bool llc_control{false};
  /// Slots without a grant of the dApp after which the scheduler takes the delegated logical channels of a UE back.
  /// Zero keeps them.
  unsigned llc_delegation_timeout_slots{200};
  /// Smallest distance in slots between the arrival of a control of RAN function 13 and the first slot that it names.
  unsigned llc_minimum_lead_slots{2};
  /// Serve RAN function 14 (E3SM-KPM): the E2SM-KPM REPORT services of the node for dApps.
  bool kpm{true};
  /// Serve RAN function 15 (E3SM-RC): dApps may set the PRB quota of slices. It is the authority of the function.
  bool rc_control{false};
  /// Serve the E2SM-RC REPORT services of the node through RAN function 15: call process outcome, UE information and
  /// on-demand report, and message copy with \c message_copy.
  bool rc_reports{false};
  /// Offer the copies of the RRC, F1AP, NGAP, E1AP and XnAP messages of the CU-CP as encoded: stream msg.copy of RAN
  /// function 17 and E2SM-RC REPORT style 1 of RAN function 15. The copies carry UE identities and NAS messages.
  bool message_copy{false};
  /// Smallest distance in slots between the arrival of a control of RAN function 15 and its target slot.
  unsigned rc_minimum_lead_slots{2};
  /// Serve RAN function 12 (E3SM-ISAC): the sensing products of the uplink grid and of the SRS channel estimates.
  bool isac{true};
  /// Interval between two records of a sensing product when a subscription states none.
  std::chrono::microseconds isac_default_interval{100000};
  /// Shortest interval between two records of a sensing product that a subscription may ask for. Zero: every one.
  std::chrono::microseconds isac_hard_floor_interval{0};
  /// Let dApps set the sensing tasks of RAN function 12: quiet windows and the sensing-slot schedule. It is the
  /// authority of the tasks.
  bool isac_tasks{false};
  /// Smallest distance in slots between the arrival of a sensing task and the slot at which the scheduler takes it up.
  unsigned isac_minimum_lead_slots{2};
  /// Largest distance in slots between a scheduling decision and the uplink slot that it allocates.
  unsigned isac_air_lead_slots{8};
  /// Slots over which the share of the uplink that sensing tasks mute is counted.
  unsigned isac_budget_window_slots{100};
  /// Largest share of the uplink RBs of a budget window that sensing tasks may mute, in thousandths.
  unsigned isac_maximum_muted_permille{100};
  /// Largest number of RBs that a quiet window may mute in one slot.
  unsigned isac_maximum_quiet_prbs{16};
  /// Serve RAN function 1, the Spectrum service model of the OpenAirInterface dApp framework, over the sources and
  /// tasks of RAN function 12. It creates the POSIX shared memory object /e3_l2_sensing of that service model.
  bool spectrum_sm{false};
  /// Serve the data channel on which dApps of the same host receive the descriptors of their shared regions. Without
  /// it no dApp is granted delivery by reference.
  bool data_channel{true};
  /// Address of the data channel socket. Empty: an abstract address of the network namespace of the process. A path
  /// in the file system reaches dApps in other containers that mount its directory.
  std::string data_channel_path;
  /// File mode of a data channel socket in the file system.
  unsigned data_channel_mode{0660};
  /// User that a peer of the data channel must run as. Absent admits every user that can reach the socket.
  std::optional<uint32_t> data_channel_uid;
  /// Rows of a shared region.
  unsigned shared_region_rows{8};
  /// Shortest time for which a row of a shared region keeps an object.
  std::chrono::microseconds shared_region_row_retention{1000};
  /// Memory of all shared regions together, in MiB.
  unsigned shared_region_budget_mib{128};
  /// Shared regions that one dApp may hold.
  unsigned shared_regions_per_dapp{8};
  /// Memory of the shared regions that one dApp may hold, in MiB.
  unsigned shared_region_budget_per_dapp_mib{64};
  /// Authentication, roles, isolation.
  dapp_e3ap_security_config security;
};

/// Uplink slots kept for spectrum sensing (dapp.sensing_slots): a repeating slot pattern on which the scheduler puts
/// no new PUSCH and, optionally, the only slots the spectrum publication offers its portable E3 subscribers.
struct dapp_sensing_slots_config {
  dapp::sensing_slot_schedule schedule{20, 9, 1};
  /// No new PUSCH on any PRB of the sensing slots (retransmissions, PUCCH and SRS are not affected).
  bool quiet_pusch{true};
  /// Portable E3 spectrum subscribers receive the sensing slots only; the other uplink slots are not read for them.
  bool portable_spectrum_only{true};
};

/// Per-RNTI publication floors for the upper-PHY telemetry streams. The
/// minimum interval is the default for subscribers that do not ask for a rate;
/// the hard floor bounds what any subscriber may request (zero = full rate).
struct dapp_telemetry_config {
  std::chrono::microseconds pusch_symbols_minimum_interval{std::chrono::milliseconds(50)};
  std::chrono::microseconds pusch_crc_minimum_interval{0};
  std::chrono::microseconds srs_channel_minimum_interval{std::chrono::milliseconds(20)};
  std::chrono::microseconds pusch_dmrs_minimum_interval{std::chrono::milliseconds(20)};
  std::chrono::microseconds pusch_grid_minimum_interval{std::chrono::milliseconds(100)};
  // Non-zero defaults: a single subscriber requesting interval 0 removes all
  // PHY-side thinning for every subscriber on that stream, so each stream ships
  // with a protective floor. Operators can still set 0 explicitly to allow
  // full-rate capture.
  std::chrono::microseconds pusch_symbols_hard_floor{std::chrono::milliseconds(10)};
  std::chrono::microseconds pusch_crc_hard_floor{std::chrono::milliseconds(1)};
  std::chrono::microseconds srs_channel_hard_floor{std::chrono::milliseconds(5)};
  std::chrono::microseconds pusch_dmrs_hard_floor{std::chrono::milliseconds(5)};
  std::chrono::microseconds pusch_grid_hard_floor{std::chrono::milliseconds(20)};
};

struct dapp_class_c_process_config {
  uint32_t                  ring_slots{4};
  uint32_t                  payload_capacity_bytes{4 * 1024 * 1024};
  std::chrono::milliseconds startup_timeout{1000};
  std::chrono::milliseconds stop_timeout{1000};
  std::chrono::milliseconds restart_backoff{100};
  std::chrono::milliseconds heartbeat_period{1000};
  std::chrono::milliseconds heartbeat_timeout{3000};
  std::chrono::milliseconds management_timeout{1000};
  uint64_t                  maximum_address_space_bytes{};
  uint64_t                  maximum_core_file_bytes{};
  bool                      require_seccomp_filter{};
  uint32_t                  maximum_open_files{512};
  uint32_t                  maximum_restart_attempts{3};
};

/// Optional bounded host-snapshot profile for low-rate portable Class-C E3 payloads.
struct dapp_portable_e3_data_config {
  uint32_t maximum_subscriptions{32};
  uint64_t maximum_retained_bytes{128ULL * 1024 * 1024};
  uint32_t maximum_object_bytes{4 * 1024 * 1024};
  uint32_t maximum_metadata_bytes{64 * 1024};
  uint32_t minimum_chunk_bytes{4 * 1024};
  uint32_t maximum_chunk_bytes{64 * 1024};
  uint64_t minimum_lease_us{100'000};
  uint64_t maximum_lease_us{10'000'000};
};

struct dapp_quiet_reservation_config {
  uint32_t maximum_retained_prb_slots{512};
  uint16_t maximum_prbs_per_slot{16};
  uint16_t duty_cycle_window_slots{100};
  uint32_t maximum_prb_slots_per_window{64};
  uint32_t maximum_source_prb_slots_per_window{64};
};

enum class dapp_initial_instance_target : uint8_t { shadow, active };

/// One fail-closed instance selected for synchronous startup before management ingress opens.
struct dapp_initial_instance_config {
  std::string                  package_manifest;
  ocudu_dapp_placement_v1      placement{OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1};
  dapp::management::backend    backend{dapp::management::backend::cpu};
  dapp_initial_instance_target target{dapp_initial_instance_target::active};
  std::chrono::milliseconds    lifecycle_timeout{1000};
};

/// Static topology and bounded control-plane resources owned by one DU process.
struct dapp_service_config {
  std::string                               catalog_root;
  std::string                               native_preflight_helper;
  std::chrono::milliseconds                 native_preflight_timeout{500};
  std::vector<std::string>                  package_manifests;
  std::vector<dapp_initial_instance_config> initial_instances;
  dapp::package_signature_config            package_signatures;
  std::vector<dapp_service_cell_config>     cells;
  uint32_t                                  nof_pusch_lanes{};
  /// Hook points per Class-A PUSCH hook (channel estimator, equalizer, receiver) for per-UE routing
  /// (1 to 8). One keeps the single-owner topology; more lets that many instances of one hook stay
  /// active at once, each serving the UEs the E3 route table sends it.
  unsigned pusch_route_slots{1};
  uint32_t nof_srs_lanes{};
  /// Lanes of the Class-A PRACH detector hook: the PRACH executor concurrency.
  uint32_t nof_prach_lanes{1};
  /// Lanes of the Class-A PUCCH detector hook: the PUCCH executor concurrency.
  uint32_t                 nof_pucch_lanes{1};
  /// Lanes of the Class-A DL beamformer hook.
  uint32_t                 nof_beamformer_lanes{1};
  uint32_t                 nof_scheduler_lanes{};
  uint32_t                 max_scheduler_ul_prbs_avoided{};
  std::chrono::nanoseconds scheduler_deadline{std::chrono::microseconds(100)};
  bool                     scheduler_evaluation_only{};
  /// Class-B output authorities (default off except avoid budget above).
  bool scheduler_allow_mcs{false};
  bool scheduler_allow_prb_limits{false};
  bool scheduler_allow_prb_preference{false};
  bool scheduler_allow_prb_assignment{false};
  bool scheduler_allow_tpc{false};
  bool scheduler_allow_layers{false};
  bool scheduler_allow_beam{false};
  /// Optional upper bound on Class-B beam_id overrides (0 = unbounded).
  uint16_t scheduler_max_beam_id{0};
  /// Reject dApp MCS farther than this from host LA when host MCS is valid.
  int16_t                                    scheduler_max_mcs_delta_from_host{28};
  uint64_t                                   host_capabilities{};
  uint64_t                                   backend_mask{1};
  std::array<uint64_t, 2>                    host_build_id{};
  std::size_t                                maximum_transactions{4096};
  std::size_t                                maximum_queued_jobs{64};
  std::size_t                                maximum_retained_jobs{1024};
  std::shared_ptr<dapp_srs_isac_report_sink> srs_isac_report_sink;
  /// Optional gNB-wide mutation authority. It must enqueue work onto the
  /// owning component's control executor.
  std::shared_ptr<dapp::e3::ran_control_handler> ran_control;
  /// Slot control plane of the DU scheduler, shared with the E3AP endpoint. Set by the application when
  /// \c e3ap_sctp is configured.
  std::shared_ptr<slot_control_plane> slot_control;
  /// Core of the Lower Layers Control RAN function, shared with the E2 agent of the DU. Set by the application when
  /// \c e3ap_sctp is configured with \c llc, or when the E2 agent serves E2SM-LLC.
  std::shared_ptr<llc::llc_service> llc_service;
  /// Core of the slice-level PRB quota of the DU, shared with its E2 agent and its operator commands. RAN function 15
  /// of the E3AP endpoint is its E3 adapter.
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  /// Core of the KPM Monitor RAN function of the DU, shared with its E2 agent. RAN function 14 of the E3AP endpoint
  /// is its E3 adapter.
  std::shared_ptr<ran_functions::ran_function_core> kpm_core;
  /// Core of the REPORT services of E2SM-RC, shared with the E2 agent of the CU-CP when the application has one. RAN
  /// function 15 of the E3AP endpoint serves it with \c rc_reports.
  std::shared_ptr<ran_functions::ran_function_core> rc_report_core;
  /// Worker that drains the seams, when the application created it for the Lower Layers Control core. The service
  /// creates its own otherwise.
  std::shared_ptr<seams::seam_drain_worker>   seam_worker;
  dapp_class_c_process_config                 class_c_process;
  std::optional<dapp_portable_e3_data_config> portable_e3_data;
  dapp_quiet_reservation_config               quiet_reservation;
  std::optional<dapp_local_e3_config>         local_e3;
  std::optional<dapp_e3ap_sctp_config>        e3ap_sctp;
  dapp_telemetry_config                       telemetry;
  std::optional<dapp_sensing_slots_config>    sensing_slots;
};

class dapp_service;

struct dapp_service_create_result {
  std::unique_ptr<dapp_service> service;
  std::string                   detail;
  explicit                      operator bool() const noexcept { return service != nullptr; }
};

/// DU-lifetime owner for native hook topology, instance lifecycle and the optional embedded E3 endpoint.
class dapp_service
{
public:
  static dapp_service_create_result create(dapp_service_config config) noexcept;

  ~dapp_service();
  dapp_service(const dapp_service&)            = delete;
  dapp_service& operator=(const dapp_service&) = delete;

  std::shared_ptr<upper_phy_dapp_hook_provider>      upper_phy_hooks() const noexcept;
  std::shared_ptr<scheduler_dapp_hook_provider>      scheduler_hooks() const noexcept;
  std::shared_ptr<scheduler_dapp_interference_cache> interference_cache() const noexcept;
  std::shared_ptr<quiet_reservation_manager>         quiet_reservations() const noexcept;
  std::shared_ptr<dapp::native_hook_registry>        native_hooks() const noexcept;
  dapp::instance_manager&                            instances() noexcept;
  bool                                               has_embedded_e3() const noexcept;
  bool                                               has_local_e3() const noexcept;
  bool                                               has_e3ap_sctp() const noexcept;
  /// Returns the SCTP port of the E3AP endpoint, or zero when the endpoint is not configured.
  uint16_t e3ap_sctp_port() const noexcept;

  /// Upper-PHY diagnostic sink feeding the E3 telemetry streams; null when the
  /// portable E3 data store is not configured.
  std::shared_ptr<phy_diagnostic_sink> phy_diagnostics() const noexcept;

  /// Publishes one gNB JSON metrics report to the E3 telemetry stream. Safe
  /// from metrics threads; returns false when no subscriber is admitted.
  bool publish_metrics_json(std::string_view json) noexcept;

  /// Sink for the same stream that may be retained beyond the service lifetime.
  std::shared_ptr<dapp_metrics_json_sink> metrics_json_sink() const noexcept;

  /// E3 side of the E2SM-DAPP service model on the E3AP endpoint; null when the endpoint is not configured.
  std::shared_ptr<e2sm_dapp_e3_bridge> e2sm_dapp_bridge() const noexcept;

  /// Stops management ingress and its job executor. Call only after DU producers have stopped.
  void stop() noexcept;

private:
  struct implementation;
  explicit dapp_service(std::unique_ptr<implementation> state_);

  std::unique_ptr<implementation> state;
};

} // namespace app_services
} // namespace ocudu
