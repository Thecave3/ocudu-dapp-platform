// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ocudu {

/// \brief Reassembles the SCTP messages of one socket from the parts that \c recvmsg() returns.
///
/// \c recvmsg() returns a message in parts when the message is longer than the buffer it is given, or when the kernel
/// starts its partial delivery, and sets \c MSG_EOR on the part that ends the message (RFC 6458, Section 3.1.4). A
/// message is handed over whole, up to the maximum length; a longer one is dropped whole, never handed over in pieces.
///
/// The buffer is allocated once, when the reassembler is created, so a message that fits takes no allocation. Without
/// \c SCTP_FRAGMENT_INTERLEAVE, which the gateways do not set, the parts of a message are not interleaved with the
/// messages of other associations of the socket. A part of another association than the one of the message in
/// progress is still taken as the start of a new message, and the message in progress is dropped.
class sctp_message_reassembler
{
public:
  /// Outcome of the part of a message that \c recvmsg() returned.
  enum class result {
    /// The message is not complete yet.
    incomplete,
    /// The message is complete, and \c message() holds it.
    complete,
    /// The message ended and was longer than the maximum length, or was cut by a part of another association.
    dropped
  };

  explicit sctp_message_reassembler(size_t max_len_) : max_len(max_len_), buffer(max_len_) {}

  /// Returns where \c recvmsg() writes the next part.
  span<uint8_t> free_space()
  {
    // A complete message was handed over: the next part starts the next message.
    if (complete) {
      filled   = 0;
      complete = false;
    }
    // A message that is dropped is read to its end into the whole buffer, whose content is not used.
    if (discarding) {
      return {buffer.data(), max_len};
    }
    return {buffer.data() + filled, max_len - filled};
  }

  /// \brief Takes a part of a message that \c recvmsg() wrote into \c free_space().
  /// \param[in] nof_bytes Number of bytes that \c recvmsg() returned.
  /// \param[in] end_of_record Whether \c recvmsg() set \c MSG_EOR.
  /// \param[in] assoc_id Association of the part.
  result on_part(size_t nof_bytes, bool end_of_record, int64_t assoc_id)
  {
    if (complete) {
      filled   = 0;
      complete = false;
    }
    if ((filled != 0 or discarding) and assoc_id != current_assoc) {
      // The message in progress ends without its last part, and the part starts a new message: it moves to the start
      // of the buffer, from where free_space() put it.
      const size_t offset = discarding ? 0 : filled;
      if (offset != 0) {
        std::memmove(buffer.data(), buffer.data() + offset, nof_bytes);
      }
      filled     = 0;
      discarding = false;
      ++nof_dropped;
      last_dropped_len = 0;
    }
    current_assoc = assoc_id;

    if (discarding) {
      dropped_len += nof_bytes;
      if (end_of_record) {
        discarding       = false;
        last_dropped_len = dropped_len;
        ++nof_dropped;
        return result::dropped;
      }
      return result::incomplete;
    }

    filled += nof_bytes;
    if (end_of_record) {
      complete = true;
      return result::complete;
    }
    if (filled >= max_len) {
      // The message is longer than the maximum length: the rest of it is read and dropped.
      discarding  = true;
      dropped_len = filled;
      filled      = 0;
    }
    return result::incomplete;
  }

  /// Message that the last part completed.
  span<const uint8_t> message() const { return {buffer.data(), complete ? filled : 0}; }

  /// Drops the message in progress, as when its association goes.
  void reset()
  {
    filled     = 0;
    discarding = false;
    complete   = false;
  }

  /// Number of messages dropped since the creation of the reassembler.
  uint64_t get_nof_dropped() const { return nof_dropped; }

  /// Length of the last message dropped for its length, or zero for one that a part of another association cut.
  size_t get_last_dropped_len() const { return last_dropped_len; }

  size_t get_max_len() const { return max_len; }

private:
  const size_t         max_len;
  std::vector<uint8_t> buffer;
  /// Bytes of the message in progress, or of the complete message.
  size_t filled = 0;
  /// Whether \c buffer holds a complete message, which the next part replaces.
  bool complete = false;
  /// Whether the message in progress is longer than the maximum length and is read to its end to be dropped.
  bool     discarding       = false;
  size_t   dropped_len      = 0;
  size_t   last_dropped_len = 0;
  int64_t  current_assoc    = 0;
  uint64_t nof_dropped      = 0;
};

} // namespace ocudu
