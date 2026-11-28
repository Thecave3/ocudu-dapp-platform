// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Reassembly of the SCTP messages that recvmsg() returns in parts (ocudu#1068).

#include "lib/gateways/sctp_message_reassembler.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <numeric>

using namespace ocudu;

namespace {

using result = sctp_message_reassembler::result;

/// Writes the next part of a message as recvmsg() does: at most the free space of the reassembler.
result write_part(sctp_message_reassembler&   reassembler,
                  const std::vector<uint8_t>& message,
                  size_t&                     offset,
                  size_t                      max_part,
                  int64_t                     assoc_id = 1)
{
  span<uint8_t> space = reassembler.free_space();
  const size_t  len   = std::min({space.size(), max_part, message.size() - offset});
  std::copy(message.begin() + offset, message.begin() + offset + len, space.begin());
  offset += len;
  return reassembler.on_part(len, offset == message.size(), assoc_id);
}

std::vector<uint8_t> make_message(size_t length)
{
  std::vector<uint8_t> message(length);
  std::iota(message.begin(), message.end(), static_cast<uint8_t>(length));
  return message;
}

} // namespace

TEST(sctp_message_reassembler_test, a_message_in_one_part_is_complete_at_once)
{
  sctp_message_reassembler reassembler(100);
  std::vector<uint8_t>     message = make_message(100);
  size_t                   offset  = 0;
  ASSERT_EQ(write_part(reassembler, message, offset, 100), result::complete);
  span<const uint8_t> out = reassembler.message();
  ASSERT_TRUE(std::equal(out.begin(), out.end(), message.begin(), message.end()));
}

TEST(sctp_message_reassembler_test, a_message_in_parts_is_complete_with_its_last_part)
{
  sctp_message_reassembler reassembler(100);
  for (size_t length : {size_t{1}, size_t{37}, size_t{100}}) {
    std::vector<uint8_t> message = make_message(length);
    size_t               offset  = 0;
    result               last    = result::incomplete;
    while (offset != message.size()) {
      last = write_part(reassembler, message, offset, 7);
      if (offset != message.size()) {
        ASSERT_EQ(last, result::incomplete);
      }
    }
    ASSERT_EQ(last, result::complete) << length;
    span<const uint8_t> out = reassembler.message();
    ASSERT_TRUE(std::equal(out.begin(), out.end(), message.begin(), message.end())) << length;
  }
  ASSERT_EQ(reassembler.get_nof_dropped(), 0U);
}

TEST(sctp_message_reassembler_test, a_message_longer_than_the_maximum_is_dropped_whole)
{
  sctp_message_reassembler reassembler(100);
  std::vector<uint8_t>     message = make_message(250);
  size_t                   offset  = 0;
  result                   last    = result::incomplete;
  while (offset != message.size()) {
    last = write_part(reassembler, message, offset, 60);
    ASSERT_TRUE(reassembler.message().empty());
  }
  ASSERT_EQ(last, result::dropped);
  ASSERT_EQ(reassembler.get_nof_dropped(), 1U);
  ASSERT_EQ(reassembler.get_last_dropped_len(), 250U);

  // The next message is taken whole.
  std::vector<uint8_t> next = make_message(42);
  offset                    = 0;
  ASSERT_EQ(write_part(reassembler, next, offset, 100), result::complete);
  span<const uint8_t> out = reassembler.message();
  ASSERT_TRUE(std::equal(out.begin(), out.end(), next.begin(), next.end()));
}

TEST(sctp_message_reassembler_test, a_part_of_another_association_drops_the_message_in_progress)
{
  sctp_message_reassembler reassembler(100);
  std::vector<uint8_t>     first  = make_message(80);
  size_t                   offset = 0;
  ASSERT_EQ(write_part(reassembler, first, offset, 30, 1), result::incomplete);

  std::vector<uint8_t> other        = make_message(20);
  size_t               other_offset = 0;
  ASSERT_EQ(write_part(reassembler, other, other_offset, 100, 2), result::complete);
  span<const uint8_t> out = reassembler.message();
  ASSERT_TRUE(std::equal(out.begin(), out.end(), other.begin(), other.end()));
  ASSERT_EQ(reassembler.get_nof_dropped(), 1U);
}

TEST(sctp_message_reassembler_test, consecutive_messages_are_each_taken_from_the_start_of_the_buffer)
{
  sctp_message_reassembler reassembler(100);
  for (size_t length : {size_t{40}, size_t{10}, size_t{100}, size_t{1}}) {
    std::vector<uint8_t> message = make_message(length);
    size_t               offset  = 0;
    ASSERT_EQ(write_part(reassembler, message, offset, 100), result::complete) << length;
    span<const uint8_t> out = reassembler.message();
    ASSERT_TRUE(std::equal(out.begin(), out.end(), message.begin(), message.end())) << length;
  }
}
