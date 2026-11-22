// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Transport-neutral core of the Lower Layers Control RAN function.
///
/// The core implements the REPORT services of O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05 once. The E2 agent serves them as
/// E2SM-LLC and the E3 agent as E3SM-LLC: each is an adapter that hands the core the octets of a subscription and
/// forwards the octets of its reports. Subscriptions that ask for the same report share one collection and one
/// encoding, whichever interface they come from.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/subcarrier_spacing.h"
#include "ocudu/ran_functions/llc/llc_control.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

class slot_control_plane;

namespace seams {
class seam_drain_worker;
} // namespace seams

namespace llc {

/// RAN function short name, as per O-RAN.WG3.TS.E2SM-LLC, Section 7.2.
constexpr const char* ran_function_short_name = "ORAN-E2SM-LLC";
/// RAN function description, as per O-RAN.WG3.TS.E2SM-LLC, Section 7.2.
constexpr const char* ran_function_description = "Lower Layers Control";
/// Object identifier of module E2SM-LLC-IEs.
constexpr const char* ran_function_oid = "1.3.6.1.4.1.53148.1.1.2.5";
/// Arcs of \c ran_function_oid.
constexpr std::array<uint32_t, 11> ran_function_oid_arcs = {1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 5};
/// Version of the specification that the core implements.
constexpr const char* specification_version = "01.00.05";

/// REPORT service styles, as per O-RAN.WG3.TS.E2SM-LLC, Section 7.4.1. The values are the RIC Style Types.
enum class report_style : uint8_t {
  /// Lower Layers Information Copy, initiated by event trigger style 1.
  information_copy = 1,
  /// Lower Layers Measurements, initiated by event trigger style 2.
  measurements = 2
};

/// \brief Source of the UE identifier that the reports carry.
///
/// E2SM identifies a UE of a gNB-DU by its gNB-CU UE F1AP ID, which the F1AP entity of the DU knows.
class ue_id_resolver
{
public:
  virtual ~ue_id_resolver() = default;

  /// Returns the gNB-CU UE F1AP ID of a UE of the DU, or nullopt while the CU has assigned none.
  virtual std::optional<uint64_t> gnb_cu_ue_f1ap_id(du_ue_index_t ue_index) = 0;

  /// Returns the UE of the DU with the given gNB-CU UE F1AP ID, or nullopt when there is none.
  virtual std::optional<du_ue_index_t> ue_index(uint64_t gnb_cu_ue_f1ap_id)
  {
    static_cast<void>(gnb_cu_ue_f1ap_id);
    return std::nullopt;
  }
};

/// Cell that the core reports on.
struct cell_config {
  du_cell_index_t    cell_index = to_du_cell_index(0);
  subcarrier_spacing scs        = subcarrier_spacing::kHz30;
  /// PLMN identity of the NR CGI of the cell, as its three octets of TS 38.413, Section 9.3.3.5.
  std::array<uint8_t, 3> plmn{};
  /// NR cell identity of the NR CGI of the cell, 36 bits.
  uint64_t nci = 0;
  /// \brief Number of slots by which the scheduler decides a slot ahead of its start on the air.
  ///
  /// The largest processing delay of the PHY. The core places the slots on the air with it when the radio sets the
  /// slot boundaries (\c slot_timing_source::radio).
  unsigned processing_delay_slots = 0;
  /// \brief Offset of the slot grid from the GPS epoch, from GPS alpha and beta of O-RAN.WG4.CUS.
  ///
  /// The core places the slots on the air with it when the slot boundaries follow the wall clock of the host
  /// (\c slot_timing_source::host_clock_gps_epoch).
  std::chrono::nanoseconds gps_epoch_offset{0};
};

/// \brief IQ format of the SRS copies, as the U-plane of O-RAN.WG4.CUS states it.
///
/// The fronthaul of the DU decompresses the SRS into the resource grid; the copy compresses the grid again with this
/// format.
struct srs_copy_format {
  /// Compression method, the values of \c udCompMeth of O-RAN.WG4.CUS, Section 8.3.3.13.
  enum class method : uint8_t { none = 0, block_floating_point = 1 };

  method compression = method::block_floating_point;
  /// IQ bit width, from 1 to 16 (from 2 for block floating point).
  unsigned iq_width = 9;
  /// \brief Whether the compression of the SRS is static, as the M-Plane configures it.
  ///
  /// A static format leaves \c udCompHdr out of the sections, as per O-RAN.WG4.CUS, Table 8.3.2-1; otherwise each
  /// section carries it.
  bool static_compression = true;
};

/// Parameters of the core.
struct service_config {
  /// Slot control plane of the scheduler: source of the measurements and of the slot time stamps. Without it the core
  /// offers no REPORT style.
  std::shared_ptr<slot_control_plane> slot_control;
  /// Worker that drains the seams: source of the CSI copies and of the head-of-line arrival times that the RLC
  /// entities report. Without it the core does not offer REPORT style 1.
  std::shared_ptr<seams::seam_drain_worker> seams;
  std::vector<cell_config>                  cells;
  /// \brief Offset between the real-time clock of the host and UTC.
  ///
  /// Zero for a host whose clock keeps UTC. A host whose clock keeps TAI states the number of leap seconds, which the
  /// core subtracts to obtain the UTC of a slot time stamp.
  std::chrono::seconds host_clock_utc_offset{0};
  /// Whether the UE identifiers of the reports carry the C-RNTI and the cell of the UE.
  bool ue_id_with_cell_rnti = true;
  /// [Implementation-defined] Largest indication message that the core builds, in octets. A report on more UEs than
  /// fit is sent as several indications. The default stays below the largest E2AP PDU that the SCTP gateway sends.
  uint32_t maximum_indication_bytes = 8000;
  /// [Implementation-defined] Largest number of CSI reports that wait for the core.
  uint32_t csi_queue_records = 4096;
  /// IQ format of the SRS copies of REPORT style 1.
  srs_copy_format srs_copy;
  /// [Implementation-defined] Largest number of SRS receptions that wait for the core. Each holds a slot of the bulk
  /// area of seam srs.raw, which has \c seams::srs_raw_bulk_slots.
  uint32_t srs_queue_records = 16;
  /// CONTROL services. They need the slot control plane.
  control_config control;
  /// \brief Whether the DU runs in the process of its CU-UP.
  ///
  /// With the seams, the core then reports the DL PDCP buffer status (O-RAN.WG3.TS.E2SM-LLC, Section 8.3.22) from the
  /// PDCP seams of the CU-UP. Otherwise it refuses that measurement.
  bool co_located_cu_up = false;
};

/// One indication of a report.
struct report {
  report_style style = report_style::measurements;
  /// Encoded E2SM-LLC-IndicationHeader. Valid during the call only.
  span<const uint8_t> indication_header;
  /// Encoded E2SM-LLC-IndicationMessage. Valid during the call only.
  span<const uint8_t> indication_message;
  du_cell_index_t     cell_index = to_du_cell_index(0);
  /// Slot of the report: the slot of the collected measurements, or the slot of the copied information.
  slot_time slot;
  /// UTC of that slot in nanoseconds since the Unix epoch, as the slot time stamp of the indication states it.
  uint64_t utc_ns = 0;
};

/// \brief Receiver of the reports of one subscription.
///
/// The core calls it from its worker thread. An implementation queues the octets or hands them to its executor: it
/// neither blocks nor calls the core.
class report_sink
{
public:
  virtual ~report_sink() = default;

  virtual void on_report(const report& indication) noexcept = 0;

  /// \brief Returns the largest indication header and message, in octets together, that the sink can send.
  ///
  /// The core does not hand a larger indication to the sink, and counts it.
  virtual size_t maximum_report_bytes() const noexcept { return SIZE_MAX; }
};

/// \brief Subscription to a report. Destroying it ends the reports: the sink is not called after the destructor
/// returns.
class subscription
{
public:
  virtual ~subscription() = default;

  virtual report_style style() const noexcept = 0;

  /// Returns the interval between two reports, or nullopt for a report that follows events.
  virtual std::optional<std::chrono::microseconds> period() const noexcept = 0;
};

/// Reasons for which the core refuses a subscription.
enum class refusal : uint8_t {
  none,
  /// The event trigger definition cannot be decoded, or asks for what the core does not evaluate.
  event_trigger_not_supported,
  /// The action definition cannot be decoded, or asks for what the core does not report.
  action_not_supported,
  /// The slot alignment or the cell of the request is not valid.
  invalid_request,
  /// The sources of the report cannot be reserved.
  resources_unavailable
};

/// Slot grid of the reports of a subscription.
struct slot_alignment {
  /// Period in slots. Values: {1, ..., 65535}.
  uint32_t every_n_slots = 1;
  /// Slot of the period at which a report is made, below \c every_n_slots.
  uint32_t phase = 0;
};

/// Request for a subscription, as both adapters state it.
struct subscription_request {
  /// Encoded E2SM-LLC-EventTrigger.
  span<const uint8_t> event_trigger;
  /// Encoded E2SM-LLC-ActionDefinition.
  span<const uint8_t> action_definition;
  /// \brief Slot grid of the reports of REPORT style 2, instead of the reporting period of the event trigger.
  ///
  /// A report is made at the slots whose index <tt>(hyper frame * 1024 + frame) * slots per frame + slot</tt> equals
  /// the phase modulo the period.
  std::optional<slot_alignment> alignment;
  /// Cell of the reports. The first cell of the core when absent.
  std::optional<du_cell_index_t> cell;
};

/// Answer of the core to a request.
struct admission {
  /// Admitted subscription, or nullptr when the request is refused.
  std::unique_ptr<subscription> admitted;
  refusal                       cause = refusal::none;
  std::string                   detail;
};

/// Counters of the core.
struct service_stats {
  /// Indications handed to the sinks.
  uint64_t nof_indications = 0;
  /// Collections of measurements, one per stream of identical subscriptions and due slot.
  uint64_t nof_collections = 0;
  /// Due slots whose lower layers snapshot the core did not get.
  uint64_t nof_missed_snapshots = 0;
  /// UEs left out of a report because the CU had not assigned their gNB-CU UE F1AP ID.
  uint64_t nof_ues_without_id = 0;
  /// Logical channels reported with their whole packet delay budget as time to live because the DU had no arrival
  /// time of their head-of-line packet.
  uint64_t nof_unknown_hol = 0;
  /// CSI reports dropped because the queue of the core was full.
  uint64_t nof_dropped_csi = 0;
  /// SRS receptions copied into at least one indication.
  uint64_t nof_srs_copies = 0;
  /// SRS receptions dropped because the queue of the core was full.
  uint64_t nof_dropped_srs = 0;
  /// SRS receptions whose copy was gone from the bulk area of seam srs.raw when the core read it.
  uint64_t nof_expired_srs = 0;
  /// SRS receptions whose RNTI the core could not attribute to a UE of the DU.
  uint64_t nof_srs_without_ue = 0;
  /// Indications not handed to a sink because they exceed what it can send (\c report_sink::maximum_report_bytes()).
  uint64_t nof_oversized_reports = 0;
  /// Reports that could not be encoded.
  uint64_t nof_encode_failures = 0;
  /// DRBs of the CU-UP whose PDCP buffer status the core could not attribute to a UE of the DU, because seam
  /// bearer.identity did not report both sides of the DRB.
  uint64_t nof_unattributed_pdcp = 0;
  /// Streams of identical subscriptions that exist.
  uint32_t nof_streams = 0;
};

/// \brief Core of the Lower Layers Control RAN function.
///
/// Every method is safe to call from any non-real-time thread.
class llc_service
{
public:
  virtual ~llc_service() = default;

  /// Returns true if the core has the sources of the given REPORT style.
  virtual bool offers(report_style style) const noexcept = 0;

  /// Returns true if the core executes controls of the given CONTROL style.
  virtual bool offers(control_style style) const noexcept = 0;

  /// \brief Returns the encoded E2SM-LLC-RANFunctionDefinition, which lists the styles that the core offers and no
  /// other.
  /// \param[in] with_control Lists the CONTROL styles as well. An adapter that accepts no control asks for the
  ///                         definition without them.
  virtual const std::vector<uint8_t>& ran_function_definition(bool with_control = false) const noexcept = 0;

  /// \brief Checks a request without subscribing.
  ///
  /// The request may lack its action definition, to check an event trigger definition alone.
  /// \return The cause of the refusal, or \c refusal::none.
  virtual refusal check(const subscription_request& request, std::string* detail = nullptr) const = 0;

  /// \brief Subscribes to a report.
  ///
  /// The sink outlives the subscription.
  virtual admission subscribe(const subscription_request& request, report_sink& sink) = 0;

  /// \brief Executes a control.
  ///
  /// The call validates the control and hands it to the scheduler. It never waits for the scheduler: the outcome of a
  /// control that reached it comes from the control thread of the core, once the scheduler has passed the last slot
  /// that the control names.
  virtual void execute_control(const control_request& request, control_completion on_complete) = 0;

  /// \brief Takes the delegated logical channels of a controller back at the next slot.
  ///
  /// For an adapter whose peer went away.
  virtual void release_controller(uint64_t controller) = 0;

  virtual control_stats get_control_stats() const noexcept = 0;

  /// Sets the source of the UE identifiers. The resolver outlives the core, or is reset before it goes.
  virtual void set_ue_id_resolver(ue_id_resolver* resolver) noexcept = 0;

  virtual service_stats stats() const noexcept = 0;
};

/// Creates the core of the Lower Layers Control RAN function.
std::shared_ptr<llc_service> create_llc_service(service_config config);

/// \brief Converts nanoseconds since the Unix epoch into the 64-bit timestamp format of RFC 5905, Section 6.
///
/// The seconds are those of the NTP era of the instant: they wrap in 2036, as the format does.
std::array<uint8_t, 8> to_ntp_timestamp(uint64_t utc_ns) noexcept;

} // namespace llc
} // namespace ocudu
