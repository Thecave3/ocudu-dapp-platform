// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu::dapp::e3 {

class e3_shared_region;

/// Encoding of the E3AP messages of a session.
enum class e3_peer_encoding : uint8_t {
  /// ASN.1 aligned PER.
  aper,
  /// Protocol Buffers.
  protobuf
};

/// \brief dApp session that a RAN function serves.
///
/// The identifiers are stable for the life of the association.
struct e3_peer {
  /// Transport association of the dApp. It is never reused.
  uint64_t association_id{};
  uint16_t dapp_id{};
  /// Capabilities granted at setup. Empty for a peer of the root grammar.
  e3ap_capabilities capabilities;
  /// Encoding of the session. The agent encodes the E3AP envelope; the octets of a service model are those of its
  /// function, which may refuse a session whose peer would read them in another encoding.
  e3_peer_encoding encoding{e3_peer_encoding::aper};
};

/// \brief Shared memory that the agent lends to its RAN functions for delivery by reference.
///
/// A function writes the bulk part of its objects into the rows of a region and names the row in the indication. The
/// agent accounts the region to its budget and hands its descriptor to every dApp whose subscription uses it.
class e3_region_pool
{
public:
  virtual ~e3_region_pool() = default;

  /// \brief Creates a region whose rows each hold one object of up to \c row_payload_bytes.
  ///
  /// The agent sets the number of rows and their retention. The region lives until its last holder releases it.
  /// \return The region, or nullptr with the reason in \c detail when the budget of the agent is exhausted.
  virtual std::shared_ptr<e3_shared_region> create_region(uint64_t row_payload_bytes, std::string& detail) noexcept = 0;

  /// \brief Creates a region with at least \c minimum_rows rows.
  ///
  /// For a function whose objects come faster than a reader can be expected to copy them: a row keeps its object
  /// until the writer has gone round the region, thus for the number of rows times the interval between two objects.
  /// A pool that sets the number of rows itself ignores the request.
  virtual std::shared_ptr<e3_shared_region>
  create_region(uint64_t row_payload_bytes, uint16_t minimum_rows, std::string& detail) noexcept
  {
    static_cast<void>(minimum_rows);
    return create_region(row_payload_bytes, detail);
  }
};

/// Subscription that the agent asks a RAN function to admit.
struct e3_subscription_context {
  e3_peer  peer;
  uint16_t subscription_id{};
  /// Number of times the subscription was modified. It wraps at 256.
  uint8_t generation{};
  /// Source of shared regions when the dApp asked for delivery by reference and may receive it. Null otherwise: the
  /// function then delivers in band.
  e3_region_pool* regions{nullptr};
  /// Size below which the bulk part of an object stays in band.
  uint32_t minimum_by_reference_bytes{};
  /// Holder of the regions of the subscription. Subscriptions of the same holder share regions; those of another
  /// holder never see them. Zero: one holder for every dApp. The agent sets the association of the dApp when it
  /// isolates the dApps from each other.
  uint64_t region_owner{};
};

/// \brief One indication of a subscription, as the service model encodes it.
///
/// The agent numbers the indications of each telemetry of a subscription from one, in the order in which the
/// function hands them over. The numbering continues across the modifications of the subscription.
struct e3_indication {
  uint16_t telemetry_id{};
  /// Encoded service-model payload. Valid during the call only.
  span<const uint8_t> payload;
  /// Location of the bulk part of the payload when it sits in a row of a region of the subscription.
  std::optional<e3ap_tensor_descriptor> by_reference;
  /// Slot in which the data was taken. The agent sends it to peers that were granted the radioTime capability.
  std::optional<e3ap_radio_time> radio_time;
};

/// \brief Destination of the indications of one subscription.
///
/// The agent implements it over the association of the dApp. It is valid during one call of
/// \c e3_subscription::drain().
class e3_indication_sink
{
public:
  virtual ~e3_indication_sink() = default;

  /// Returns true while the association has room for one more indication of the largest size.
  virtual bool ready() const noexcept = 0;

  /// \brief Fragments and sends one indication.
  /// \return False if the indication was dropped. The agent counts the drop.
  virtual bool send(const e3_indication& indication) noexcept = 0;

  /// Counts one object that the filters of the subscription rejected.
  virtual void count_filtered() noexcept = 0;

  /// Counts one object that the service model could not deliver.
  virtual void count_dropped() noexcept = 0;
};

/// \brief Subscription of one dApp to telemetry of one RAN function.
///
/// The agent owns it. Destroying it releases what the function reserved for it. Every method runs on the worker of
/// the agent.
class e3_subscription
{
public:
  virtual ~e3_subscription() = default;

  /// Returns the interval between indications that the function applies, or nullopt for a subscription without streams.
  virtual std::optional<std::chrono::microseconds> granted_interval() const noexcept { return std::nullopt; }

  /// \brief Hands the pending indications to the sink, oldest first.
  /// \return False if the sink ran out of room before the subscription was empty.
  virtual bool drain(e3_indication_sink& sink) noexcept
  {
    static_cast<void>(sink);
    return true;
  }

  /// \brief Takes over from the subscription that this one replaces in a modification.
  ///
  /// The agent drains \c predecessor first. Both subscriptions were admitted by the same function. The loss counters
  /// that the service model reports continue from those of the predecessor.
  virtual void succeed(const e3_subscription& predecessor) noexcept { static_cast<void>(predecessor); }

  /// \brief Returns the regions whose rows the indications of the subscription name.
  ///
  /// The set is fixed at admission. The agent sends the descriptor of each region to the dApp before it answers the
  /// request, and states the first one in the response.
  virtual std::vector<std::shared_ptr<e3_shared_region>> regions() const { return {}; }
};

/// Answer of a RAN function to a subscription request.
struct e3_subscription_admission {
  /// Admitted subscription, or nullptr when the request is refused.
  std::unique_ptr<e3_subscription> subscription;
  e3ap_cause                       cause{e3ap_cause::unspecified};
  std::string                      detail;

  static e3_subscription_admission refuse(e3ap_cause cause_, std::string detail_)
  {
    return {nullptr, cause_, std::move(detail_)};
  }
};

/// Control that a dApp asks a RAN function to execute, after reassembly.
struct e3_control_request {
  e3_peer peer;
  /// Handle of the control. A function that completes the control later returns it to the agent.
  uint64_t token{};
  uint16_t control_id{};
  /// Service-model body of the control. Valid during the call only.
  span<const uint8_t> data;
  /// Slot at which the dApp wants the control applied.
  std::optional<e3ap_time_target> target_time;
  /// Number of slots after which the RAN reverts the control. Zero keeps it.
  std::optional<uint32_t> validity_slots;
};

/// Result of a control.
struct e3_control_outcome {
  bool positive{};
  /// Cause of a negative outcome.
  e3ap_cause  cause{e3ap_cause::unspecified};
  std::string detail;
  /// Encoded service-model outcome. It may accompany a negative outcome.
  std::vector<uint8_t> outcome;
  /// Slot at which the control took effect, or the slot seen when the target was missed.
  std::optional<e3ap_radio_time> applied_time;
  /// True when the function could not read the body of the control.
  bool malformed{};

  static e3_control_outcome refuse(e3ap_cause cause_, std::string detail_, bool malformed_ = false)
  {
    e3_control_outcome result;
    result.cause     = cause_;
    result.detail    = std::move(detail_);
    result.malformed = malformed_;
    return result;
  }
};

/// Receives the outcomes of the controls that a RAN function completes after \c e3_ran_function::execute() returned.
class e3_control_completer
{
public:
  virtual ~e3_control_completer() = default;

  /// Completes the control with the given token. The agent answers the dApp if it is still connected.
  virtual void complete(uint64_t token, e3_control_outcome outcome) noexcept = 0;
};

/// Static properties of a RAN function.
struct e3_ran_function_traits {
  /// Whether the controls of the function accept a target slot and a validity.
  bool timed_controls{false};
  /// Largest reassembled control body that the function reads.
  uint32_t maximum_control_bytes{e3ap_maximum_fragment_bytes};
};

/// \brief RAN function served by the E3 agent.
///
/// The agent owns its functions and fixes their set at creation. It calls every method from its worker thread, never
/// from a radio thread, and a function never blocks that worker on the radio. A function obtains its data from
/// sources that the radio threads feed without waiting: the portable data store, the seams, the slot control plane.
class e3_ran_function
{
public:
  virtual ~e3_ran_function() = default;

  /// Returns what the setup response advertises for the function: identifier, name, version, object identifier,
  /// telemetry and control identifiers and the encoded function data.
  virtual const e3ap_ran_function_definition& definition() const noexcept = 0;

  virtual e3_ran_function_traits traits() const noexcept { return {}; }

  /// \brief Admits a subscription request, or the request that a modification produces.
  ///
  /// The agent has checked that the function advertises every identifier of the request. The default serves a
  /// function without telemetry: it admits a subscription that names controls only.
  virtual e3_subscription_admission admit(const e3_subscription_context&   context,
                                          const e3ap_subscription_request& request);

  /// \brief Executes a control.
  /// \return The outcome, or nullopt when the function completes the control from \c poll() with the token of the
  /// request.
  virtual std::optional<e3_control_outcome> execute(const e3_control_request& request)
  {
    static_cast<void>(request);
    return e3_control_outcome::refuse(e3ap_cause::unsupported_ran_function,
                                      "no control endpoint for this RAN function");
  }

  /// Runs the periodic work of the function and completes the controls that are due. Called at every tick of the agent.
  virtual void poll(e3_control_completer& completer) noexcept { static_cast<void>(completer); }

  /// \brief Tells the function that the association of a dApp closed.
  ///
  /// For a function that holds state of a dApp beyond its subscriptions, such as what its controls put in force. The
  /// subscriptions of the dApp are destroyed apart from this call. A dApp that returns does so on another association.
  virtual void on_peer_closed(const e3_peer& peer) noexcept { static_cast<void>(peer); }

  /// True while a control waits for an outcome that \c poll() will collect. The agent then polls at its short
  /// interval, so the answer leaves within that interval of the outcome instead of at the next regular tick.
  virtual bool has_deferred_controls() const noexcept { return false; }
};

} // namespace ocudu::dapp::e3
