// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Bulk data by reference to a co-located Near-RT RIC.
///
/// An OCUDU extension at the level of the service model: a RIC on the host of the E2 node wraps the RIC Action
/// Definition of a REPORT action in \c OCUDU-BulkActionDefinition to ask for delivery by reference. The node then
/// wraps the RIC Indication Header of each indication of the action in \c OCUDU-BulkIndicationHeader: either the
/// indication message travels in band as usual, with the reason, or it is written to a row of a sealed memory
/// region and the RIC Indication Message is empty. The RIC receives the read-only descriptor of the region on the
/// data channel of docs/dapp/e3_data_channel.md. The module is schemas/e2/e2sm-ocudu-bulk.asn; the encodings are
/// those of its aligned PER.

#pragma once

#include "ocudu/adt/span.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ocudu {

/// \c magic of the wrappers: the octets "OCBR".
constexpr std::array<uint8_t, 4> e2_bulk_magic = {0x4f, 0x43, 0x42, 0x52};

/// OCUDU-BulkActionDefinition: the action definition of the service model and the request for delivery by reference.
struct e2_bulk_action_definition {
  /// Smallest indication message, in octets, that the node delivers by reference. A smaller one travels in band.
  uint32_t minimum_bytes = 0;
  /// RIC Action Definition of the service model, as the RIC would send it without the extension.
  std::vector<uint8_t> action_definition;
};

/// Why the indication message of an action that asked for delivery by reference travels in band.
enum class e2_bulk_in_band_reason : uint8_t {
  /// The message is smaller than the minimum of the action.
  below_minimum = 0,
  /// The RIC has not connected the data channel; the header offers it.
  channel_not_connected = 1,
  /// The node has no data channel for the RIC: the bulk plane is not configured, or the RIC is not on the host.
  no_data_channel = 2,
  /// The role of the RIC does not grant delivery by reference.
  not_authorised = 3,
  /// The service model of the action delivers in band only.
  not_served = 4,
  /// No row of the region was free, or the message exceeds a row.
  row_unavailable = 5,
};

/// OCUDU-BulkDataChannel: where and how the RIC connects the data channel.
struct e2_bulk_data_channel {
  /// Address of the channel. A leading '@' names the abstract namespace.
  std::string path;
  /// Token of the HELLO of the RIC.
  std::array<uint8_t, 16> token{};
  /// Identifier that the HELLO of the RIC states: the index of the RIC among the RICs of the node.
  uint16_t peer_identifier = 0;
};

/// OCUDU-BulkInBand.
struct e2_bulk_in_band {
  e2_bulk_in_band_reason reason = e2_bulk_in_band_reason::not_served;
  /// Present while the RIC may connect the data channel and has not.
  std::optional<e2_bulk_data_channel> data_channel;
};

/// OCUDU-BulkReference: the row that holds the encoded indication message of the service model.
struct e2_bulk_reference {
  /// Name of the region, as the REGION message of the data channel names it.
  std::string region_name;
  uint16_t    row_index   = 0;
  uint32_t    byte_offset = 0;
  uint32_t    byte_length = 0;
  /// Seqlock generation of the row when the node wrote it. A reader that finds another discards its copy.
  uint64_t generation = 0;
  /// Realtime clock of the node host, in nanoseconds, until which the node does not rewrite the row.
  std::optional<uint64_t> lease_expiry_ns;
};

/// OCUDU-BulkIndicationHeader.
struct e2_bulk_indication_header {
  std::variant<e2_bulk_in_band, e2_bulk_reference> delivery;
  /// RIC Indication Header of the service model.
  std::vector<uint8_t> indication_header;
};

/// \brief Decodes a RIC Action Definition as OCUDU-BulkActionDefinition.
/// \return The wrapper, or nullopt when the octets are not one: they are then the action definition of the model.
std::optional<e2_bulk_action_definition> decode_e2_bulk_action_definition(span<const uint8_t> octets);

/// Encodes OCUDU-BulkActionDefinition.
std::vector<uint8_t> encode_e2_bulk_action_definition(const e2_bulk_action_definition& definition);

/// Encodes OCUDU-BulkIndicationHeader.
std::vector<uint8_t> encode_e2_bulk_indication_header(const e2_bulk_indication_header& header);

/// Decodes OCUDU-BulkIndicationHeader, or returns nullopt.
std::optional<e2_bulk_indication_header> decode_e2_bulk_indication_header(span<const uint8_t> octets);

/// Writer of the rows of one region: the region of one RAN function for one RIC.
class e2_bulk_writer
{
public:
  virtual ~e2_bulk_writer() = default;

  /// Largest indication message that a row holds, in octets.
  virtual size_t maximum_bytes() const noexcept = 0;

  /// \brief Copies an indication message into the next row and publishes it. Safe from any thread but a radio one.
  /// \return The reference of the row, or nullopt when the message exceeds a row or the next row is within its lease.
  virtual std::optional<e2_bulk_reference> write(span<const uint8_t> message) noexcept = 0;
};

/// \brief Session of the bulk plane with the Near-RT RIC of one TNL association. Destroying it ends the session: its
/// token, its connection and its regions.
class e2_bulk_session
{
public:
  virtual ~e2_bulk_session() = default;

  /// Returns true while the RIC holds an authenticated connection of the data channel.
  virtual bool connected() const noexcept = 0;

  /// \brief Returns what the RIC needs to connect the data channel. A token that expired is replaced.
  virtual e2_bulk_data_channel offer() = 0;

  /// \brief Returns the writer of the region of a RAN function, shared by the actions of the RIC on that function.
  ///
  /// The region is made at the first call and granted to the RIC once its connection is authenticated. It is revoked
  /// when its last writer goes. Nullptr when the budget of the plane has no room for it.
  virtual std::shared_ptr<e2_bulk_writer> writer(uint16_t ran_function_id) = 0;
};

/// Counters of the bulk plane.
struct e2_bulk_plane_stats {
  uint64_t sessions_opened = 0;
  uint64_t regions_made    = 0;
  uint64_t regions_refused = 0;
  uint64_t rows_written    = 0;
  /// Writes that found the next row within its lease, or a message larger than a row.
  uint64_t rows_unavailable = 0;
  uint32_t live_regions     = 0;
  uint64_t region_bytes     = 0;
};

/// \brief Bulk plane of an E2 node for co-located Near-RT RICs.
///
/// One data channel serves every RIC of the node. Every method is safe from any thread but a radio one.
class e2_bulk_plane
{
public:
  virtual ~e2_bulk_plane() = default;

  /// \brief Opens the session of a RIC.
  /// \param ric_index    Index of the RIC among the RICs of the node: the identifier of its HELLO.
  /// \param required_uid User that the process of the RIC must run as on the data channel (\c SO_PEERCRED).
  /// \return The session, or nullptr when the system gave no random bytes for the token.
  virtual std::unique_ptr<e2_bulk_session> open_session(unsigned ric_index, std::optional<uint32_t> required_uid) = 0;

  /// Returns the address of the data channel. A leading '@' names the abstract namespace.
  virtual const std::string& path() const noexcept = 0;

  /// Returns the largest indication message that a row holds, in octets.
  virtual size_t maximum_row_bytes() const noexcept = 0;

  virtual e2_bulk_plane_stats stats() const noexcept = 0;
};

/// Parameters of the bulk plane.
struct e2_bulk_plane_config {
  /// Address of the data channel. Empty selects an abstract name unique to the process.
  std::string path;
  /// File mode of a socket in the file system.
  uint32_t mode = 0660;
  /// User that every peer of the channel must run as. Absent admits every user that can reach the socket.
  std::optional<uint32_t> allowed_uid;
  /// Rows of a region.
  uint16_t rows = 8;
  /// Largest indication message of a row, in octets.
  uint64_t row_bytes = 4 * 1024 * 1024;
  /// Shortest time for which a written row keeps its octets.
  std::chrono::microseconds row_retention{1000};
  /// Memory of all regions together, in octets.
  uint64_t budget_bytes = 128 * 1024 * 1024;
  /// Time for which the token of an offer admits a connection.
  std::chrono::milliseconds token_lifetime{30000};
};

/// \brief Creates the bulk plane, or returns nullptr with the reason in \c detail.
///
/// Available when the node is built with the dApp library (\c ENABLE_DAPP).
std::shared_ptr<e2_bulk_plane> create_e2_bulk_plane(const e2_bulk_plane_config& config, std::string* detail = nullptr);

} // namespace ocudu
