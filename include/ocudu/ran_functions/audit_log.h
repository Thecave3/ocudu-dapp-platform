// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Audit log of the peers of the RAN functions, shared by the E2 agent and the E3 agent.
///
/// The agents record associations, refusals and controls from their own executors, never from a radio thread. A
/// record is a fixed-size value pushed into a bounded lock-free queue: recording neither blocks nor allocates, and a
/// record that finds the queue full is counted as dropped. A thread of the log formats the records as text lines and
/// writes them to the logger \c AUDIT, and keeps the last ones for the inventory and the tests.

#pragma once

#include "ocudu/ran_functions/ran_function_core.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// What an audit record states.
enum class audit_event : uint8_t {
  /// An association of a peer came up, with the identity and the role of the peer.
  association_up,
  /// An association of a peer went down.
  association_down,
  /// An association or a setup was refused: failed authentication, no role.
  association_refused,
  /// A subscription was refused.
  subscription_refused,
  /// A control was refused before it reached its RAN function.
  control_refused,
  /// A control reached its RAN function; the record states its outcome.
  control,
  /// The data channel refused the connection of a peer that holds an association.
  data_channel_refused
};

const char* to_string(audit_event event) noexcept;

/// Why a peer was refused, as the counters of its peer sort the refusal.
enum class audit_refusal : uint8_t {
  /// Not a refusal of a grant: a request out of order, malformed, unknown or beyond a limit.
  other,
  /// No role is bound to the identity of the peer.
  no_role,
  /// The role does not grant the RAN function.
  function_not_granted,
  /// The role does not grant the telemetry identifier (E2: REPORT style).
  telemetry_not_granted,
  /// The role does not grant the control identifier (E2: CONTROL style).
  control_not_granted,
  /// The transport refused the peer: failed DTLS handshake, address not admitted.
  authentication,
  /// The data channel was refused: delivery by reference not granted, channel not connected, or its connection
  /// refused.
  data_channel
};

const char* to_string(audit_refusal kind) noexcept;

class peer_counter;

/// One audit record. Fixed size: it is copied into the queue without allocation.
struct audit_record {
  /// [Implementation-defined] Longest identity and detail text kept; longer text is cut.
  static constexpr size_t text_length = 63;

  audit_event       event     = audit_event::control;
  control_interface interface = control_interface::local;
  /// UTC of the record in nanoseconds since the Unix epoch. Zero: the log stamps it.
  uint64_t utc_ns = 0;
  /// Association of the peer on its interface.
  uint64_t association = 0;
  /// E3: dApp identifier. E2: zero.
  uint32_t peer_id      = 0;
  uint16_t ran_function = 0;
  /// Telemetry identifier, control identifier, or E2 style.
  uint16_t item = 0;
  /// The control or the request took effect.
  bool positive = false;
  /// Cause of a refusal or of a negative outcome, as the interface numbers it.
  uint16_t cause = 0;
  /// Kind of a refusal, for the counters of the peer.
  audit_refusal refusal = audit_refusal::other;
  /// Slot that the control named, when it named one.
  slot_time target_slot;
  /// Slot at which the control took effect, when known.
  slot_time applied_slot;
  /// Identity of the peer and its role, as "<identity> role=<role>".
  std::array<char, text_length + 1> peer{};
  /// Reason of a refusal, or name of the cause.
  std::array<char, text_length + 1> detail{};

  /// True when the record states a refusal.
  bool is_refusal() const noexcept;

  /// Copies text into a field, cut to its length.
  static void set_text(std::array<char, text_length + 1>& field, const std::string& text) noexcept;
};

/// Counters of the audit log.
struct audit_counters {
  uint64_t recorded = 0;
  /// Records lost because the queue was full.
  uint64_t dropped = 0;
  /// Records written to the logger.
  uint64_t written = 0;
};

/// Audit log of the process.
class audit_log
{
public:
  /// [Implementation-defined] Records that wait for the writer, at most.
  static constexpr size_t queue_size = 4096;
  /// [Implementation-defined] Records kept for \c recent().
  static constexpr size_t recent_size = 256;

  /// Returns the audit log of the process. Its writer starts with the first record.
  static audit_log& instance();

  virtual ~audit_log() = default;

  /// Records an event. Never blocks and never allocates; returns false when the record was dropped.
  virtual bool record(const audit_record& record) noexcept = 0;

  /// \brief Records an event and counts it in the counters of its peer.
  ///
  /// The counters move whether or not the queue takes the record. A null \p counter counts nothing.
  bool record_for(peer_counter* counter, const audit_record& record) noexcept;

  /// Writes what waits, from the calling thread. For tests and for a clean stop.
  virtual void flush() = 0;

  /// Returns the last records written, oldest first.
  virtual std::vector<audit_record> recent() const = 0;

  virtual audit_counters counters() const noexcept = 0;

  /// Formats a record as the text line that the log writes.
  static std::string format(const audit_record& record);

private:
  static std::string format_fields(const audit_record& record);
};

} // namespace ran_functions
} // namespace ocudu
