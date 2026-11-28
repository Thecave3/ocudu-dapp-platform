// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/asn1/e2sm/e2sm_dapp.h"
#include <gtest/gtest.h>

#define E2SM_DAPP_NS asn1::e2sm_dapp
#define E2SM_DAPP_SET_STRING(dst, text) dst.from_string(text)
#define E2SM_DAPP_SET_OCTETS(dst, ptr, n) dst.from_bytes(ocudu::span<const uint8_t>(ptr, n))

#include "e2sm_dapp_fixtures.inc"
#include "e2sm_dapp_golden.h"

using namespace asn1;
using namespace asn1::e2sm_dapp;
using ocudu::byte_buffer;

namespace {

std::vector<uint8_t> from_hex(std::string_view hex)
{
  std::vector<uint8_t> out(hex.size() / 2);
  octet_string_helper::hex_string_to_octets(out, hex);
  return out;
}

uint64_t fnv1a64(const std::vector<uint8_t>& bytes)
{
  uint64_t hash = 14695981039346656037ULL;
  for (uint8_t b : bytes) {
    hash ^= b;
    hash *= 1099511628211ULL;
  }
  return hash;
}

template <class T>
bool pack_to(std::vector<uint8_t>& out, const T& value)
{
  byte_buffer buf;
  bit_ref     bref(buf);
  if (value.pack(bref) != OCUDUASN_SUCCESS) {
    return false;
  }
  out.assign(buf.begin(), buf.end());
  return true;
}

template <class T>
OCUDUASN_CODE unpack_from(T& value, const std::vector<uint8_t>& bytes)
{
  byte_buffer buf = byte_buffer::create(bytes).value();
  cbit_ref    bref(buf);
  return value.unpack(bref);
}

/// Bytes of a reference vector, or its length and hash when it is too long to list.
struct golden {
  bool                 inlined = false;
  std::vector<uint8_t> bytes;
  size_t               length = 0;
  uint64_t             hash   = 0;
};

golden find_golden(const std::string& name)
{
  golden g;
  for (const auto& v : libe3_e2sm_dapp_test::golden_vectors) {
    if (name == v.name) {
      g.inlined = true;
      g.bytes   = from_hex(v.hex);
      return g;
    }
  }
  for (const auto& h : libe3_e2sm_dapp_test::golden_hashes) {
    if (name == h.name) {
      g.length = h.length;
      g.hash   = h.fnv1a64;
      return g;
    }
  }
  ADD_FAILURE() << "no reference vector named " << name;
  return g;
}

/// Packs the input to the bytes of the reference vector, unpacks them to the input, and packs that again.
template <class T>
void check_golden(const std::string& name, const T& input)
{
  SCOPED_TRACE(name);
  golden               g = find_golden(name);
  std::vector<uint8_t> packed;
  ASSERT_TRUE(pack_to(packed, input));
  if (g.inlined) {
    ASSERT_EQ(g.bytes, packed);
  } else {
    ASSERT_EQ(g.length, packed.size());
    ASSERT_EQ(g.hash, fnv1a64(packed));
  }
  T unpacked;
  ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, packed));
  ASSERT_TRUE(unpacked == input);
  std::vector<uint8_t> repacked;
  ASSERT_TRUE(pack_to(repacked, unpacked));
  ASSERT_EQ(packed, repacked);
}

} // namespace

class e2sm_dapp_asn1_test : public ::testing::Test
{
protected:
  void SetUp() override
  {
    // The refusals under test log errors.
    ocudulog::fetch_basic_logger("ASN1").set_level(ocudulog::basic_levels::none);
    ocudulog::init();
  }
};

#define CHECK_GOLDEN(name) check_golden(#name, e2sm_dapp_fixtures::name())

TEST_F(e2sm_dapp_asn1_test, every_reference_vector_packs_to_its_bytes_and_unpacks_back)
{
  CHECK_GOLDEN(et_f1);
  CHECK_GOLDEN(ad_style1);
  CHECK_GOLDEN(ad_style2);
  CHECK_GOLDEN(ad_style_max);
  CHECK_GOLDEN(ih1_full);
  CHECK_GOLDEN(ih1_min);
  CHECK_GOLDEN(ih1_bounds);
  CHECK_GOLDEN(ih2_full);
  CHECK_GOLDEN(ih2_min);
  CHECK_GOLDEN(im1_small);
  CHECK_GOLDEN(im1_one);
  CHECK_GOLDEN(im1_max);
  CHECK_GOLDEN(im2_empty);
  CHECK_GOLDEN(im2_one);
  CHECK_GOLDEN(im2_multi);
  CHECK_GOLDEN(im2_255);
  CHECK_GOLDEN(im2_256);
  CHECK_GOLDEN(ch1_full);
  CHECK_GOLDEN(ch1_min);
  CHECK_GOLDEN(ch1_bounds);
  CHECK_GOLDEN(cm1_small);
  CHECK_GOLDEN(cm1_one);
  CHECK_GOLDEN(cm1_large);
  CHECK_GOLDEN(co1_full);
  CHECK_GOLDEN(co1_min);
  CHECK_GOLDEN(co1_tsseq);
  CHECK_GOLDEN(co1_payload);
  CHECK_GOLDEN(fd_min);
  CHECK_GOLDEN(fd_report);
  CHECK_GOLDEN(fd_full);
  CHECK_GOLDEN(fd_ctrl);
}

TEST_F(e2sm_dapp_asn1_test, every_reference_vector_is_checked)
{
  // 27 listed vectors and 4 by hash.
  ASSERT_EQ(27U, std::size(libe3_e2sm_dapp_test::golden_vectors));
  ASSERT_EQ(4U, std::size(libe3_e2sm_dapp_test::golden_hashes));
}

TEST_F(e2sm_dapp_asn1_test, absent_stamps_differ_from_present_zero)
{
  e2sm_dapp_ctrl_hdr_s absent = e2sm_dapp_fixtures::ch1_min();
  e2sm_dapp_ctrl_hdr_s zero   = absent;
  auto&                f      = zero.ric_ctrl_hdr_formats.ctrl_hdr_format1();
  f.timestamp_present         = true;
  f.sequence_id_present       = true;

  std::vector<uint8_t> absent_bytes;
  std::vector<uint8_t> zero_bytes;
  ASSERT_TRUE(pack_to(absent_bytes, absent));
  ASSERT_TRUE(pack_to(zero_bytes, zero));
  ASSERT_EQ(from_hex("180100020100"
                     "0100"),
            zero_bytes);
  ASSERT_NE(absent_bytes, zero_bytes);

  e2sm_dapp_ctrl_hdr_s unpacked;
  ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, zero_bytes));
  ASSERT_TRUE(unpacked.ric_ctrl_hdr_formats.ctrl_hdr_format1().sequence_id_present);
  ASSERT_EQ(0, unpacked.ric_ctrl_hdr_formats.ctrl_hdr_format1().sequence_id);
  ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, absent_bytes));
  ASSERT_FALSE(unpacked.ric_ctrl_hdr_formats.ctrl_hdr_format1().sequence_id_present);
  ASSERT_FALSE(unpacked.ric_ctrl_hdr_formats.ctrl_hdr_format1().timestamp_present);
}

TEST_F(e2sm_dapp_asn1_test, integers_of_two_to_the_8k_minus_1_take_a_leading_zero_octet)
{
  for (auto [value, hex] : std::initializer_list<std::pair<int64_t, const char*>>{
           {127, "017f"}, {128, "020080"}, {32768, "03008000"}, {-128, "0180"}, {-129, "02ff7f"}, {0, "0100"}}) {
    e2sm_dapp_ctrl_outcome_s out;
    auto&                    f = out.ric_ctrl_outcome_formats.ctrl_outcome_format1();
    f.sequence_id_present      = true;
    f.sequence_id              = value;
    std::vector<uint8_t> bytes;
    ASSERT_TRUE(pack_to(bytes, out));
    ASSERT_EQ(from_hex(std::string("08") + hex), bytes) << value;
    e2sm_dapp_ctrl_outcome_s unpacked;
    ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, bytes));
    ASSERT_EQ(value, unpacked.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id);
  }
}

TEST_F(e2sm_dapp_asn1_test, ran_function_instance_round_trips)
{
  e2sm_dapp_ran_function_definition_s def             = e2sm_dapp_fixtures::fd_full();
  def.ran_function_name.ran_function_instance_present = true;
  def.ran_function_name.ran_function_instance         = 3;
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(pack_to(bytes, def));
  e2sm_dapp_ran_function_definition_s unpacked;
  ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, bytes));
  ASSERT_TRUE(unpacked == def);
  ASSERT_TRUE(unpacked != e2sm_dapp_fixtures::fd_full());
}

TEST_F(e2sm_dapp_asn1_test, control_outcome_payload_of_16k_octets_or_more_matches_a_second_encoder)
{
  // The reference vectors stop at an outcome payload of 10 octets. These are the encodings that asn1c (the pinned
  // third_party/asn1c, aligned PER) gives for co1_with(true, pattern(n, 5, 1)): their length and FNV-1a hash. From
  // 16384 octets on the payload is fragmented, as per X.691 - Section 11.9.3.8.
  struct second_encoder_vector {
    size_t   nof_octets;
    size_t   length;
    uint64_t fnv1a64;
  };
  static const second_encoder_vector vectors[] = {{127, 140, 0x59059ca479a76d45ULL},
                                                  {128, 142, 0xe2ac5ea5d87f46b6ULL},
                                                  {16383, 16397, 0xcdba158d540a6718ULL},
                                                  {16384, 16398, 0x9b7b7fd7e5980a9fULL},
                                                  {65536, 65550, 0xadaf11e65cf59ad2ULL},
                                                  {100000, 100016, 0xacccb0c3792aa9faULL}};
  for (const second_encoder_vector& v : vectors) {
    SCOPED_TRACE(v.nof_octets);
    std::vector<uint8_t>     payload = e2sm_dapp_fixtures::pattern(v.nof_octets, 5, 1);
    e2sm_dapp_ctrl_outcome_s out     = e2sm_dapp_fixtures::co1_with(true, payload);
    std::vector<uint8_t>     bytes;
    ASSERT_TRUE(pack_to(bytes, out));
    ASSERT_EQ(v.length, bytes.size());
    ASSERT_EQ(v.fnv1a64, fnv1a64(bytes));
    e2sm_dapp_ctrl_outcome_s unpacked;
    ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, bytes));
    ASSERT_TRUE(unpacked == out);
  }
}

TEST_F(e2sm_dapp_asn1_test, values_outside_the_grammar_fail_to_pack)
{
  std::vector<uint8_t> bytes;

  // Empty payload and a payload of 32769 octets.
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_fixtures::im1_with({})));
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_fixtures::cm1_with(std::vector<uint8_t>(32769, 1))));

  // An identifier above 4294967295.
  e2sm_dapp_ctrl_hdr_s hdr                            = e2sm_dapp_fixtures::ch1_min();
  hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1().dapp_id = 4294967296ULL;
  ASSERT_FALSE(pack_to(bytes, hdr));

  // A subscription item without functions, and a list of 257 items.
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_fixtures::im2_with(e2sm_dapp_fixtures::make_subs({1}, {{}}))));
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_fixtures::im2_many(257, 1)));

  // No format selected.
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_ind_hdr_s{}));
  ASSERT_FALSE(pack_to(bytes, e2sm_dapp_ind_msg_s{}));

  // A character outside PrintableString, an empty name, a name of 151 characters.
  e2sm_dapp_ran_function_definition_s def = e2sm_dapp_fixtures::fd_full();
  def.ran_function_name.ran_function_short_name.from_string("E2SM_DAPP");
  ASSERT_FALSE(pack_to(bytes, def));
  def.ran_function_name.ran_function_short_name.from_string("");
  ASSERT_FALSE(pack_to(bytes, def));
  def.ran_function_name.ran_function_short_name.from_string(std::string(151, 'a'));
  ASSERT_FALSE(pack_to(bytes, def));

  // Three report styles, no control style.
  def = e2sm_dapp_fixtures::fd_full();
  def.ran_function_definition_report.ric_report_style_list.resize(3);
  ASSERT_FALSE(pack_to(bytes, def));
  def = e2sm_dapp_fixtures::fd_full();
  def.ran_function_definition_ctrl.ric_ctrl_style_list.resize(0);
  ASSERT_FALSE(pack_to(bytes, def));

  // An extension marker that is set.
  e2sm_dapp_ind_msg_s msg = e2sm_dapp_fixtures::im1_small();
  msg.ext                 = true;
  ASSERT_FALSE(pack_to(bytes, msg));
}

TEST_F(e2sm_dapp_asn1_test, malformed_input_fails_to_unpack)
{
  // Every truncation of every listed vector either fails or decodes, and never reads past the buffer.
  for (const auto& v : libe3_e2sm_dapp_test::golden_vectors) {
    std::vector<uint8_t> bytes = from_hex(v.hex);
    std::string          name  = v.name;
    for (size_t keep = 0; keep < bytes.size(); ++keep) {
      std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + keep);
      if (cut.empty()) {
        continue;
      }
      if (name.rfind("ih", 0) == 0) {
        e2sm_dapp_ind_hdr_s x;
        (void)unpack_from(x, cut);
      } else if (name.rfind("im", 0) == 0) {
        e2sm_dapp_ind_msg_s x;
        (void)unpack_from(x, cut);
      } else if (name.rfind("ch", 0) == 0) {
        e2sm_dapp_ctrl_hdr_s x;
        ASSERT_NE(OCUDUASN_SUCCESS, unpack_from(x, cut)) << name << " " << keep;
      } else if (name.rfind("cm", 0) == 0) {
        e2sm_dapp_ctrl_msg_s x;
        ASSERT_NE(OCUDUASN_SUCCESS, unpack_from(x, cut)) << name << " " << keep;
      } else if (name.rfind("fd", 0) == 0) {
        e2sm_dapp_ran_function_definition_s x;
        ASSERT_NE(OCUDUASN_SUCCESS, unpack_from(x, cut)) << name << " " << keep;
      }
    }
  }

  // A format beyond the defined ones: the extension bit of the CHOICE is set.
  e2sm_dapp_ind_hdr_s hdr;
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL, unpack_from(hdr, from_hex("4000")));
  e2sm_dapp_ctrl_hdr_s ctrl_hdr;
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL, unpack_from(ctrl_hdr, from_hex("4000")));

  // An identifier outside its root: ch1_min with the extension bit of ran-function-id set.
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL, unpack_from(ctrl_hdr, from_hex("040101000002")));

  // A timestamp of nine octets that is not a sign extension.
  e2sm_dapp_ctrl_outcome_s out;
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL, unpack_from(out, from_hex("1009010000000000000000")));

  // A data length of 4 octets with 2 present.
  e2sm_dapp_ind_msg_s msg;
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL, unpack_from(msg, from_hex("0000040003dead")));
}

TEST_F(e2sm_dapp_asn1_test, extension_additions_of_a_peer_are_skipped)
{
  // ch1_min with the extension bit of the format set, and one addition of two octets after the root.
  // Bits: 0 (sequence) 0 (choice) 1 (format ext) 00 (optionals) 0 00 (ran-function-id), then 01, 00 02 (dapp-id),
  // then 0 000000 (one addition) 1 (present), aligned, length 02, octets aa bb.
  e2sm_dapp_ctrl_hdr_s hdr;
  ASSERT_EQ(OCUDUASN_SUCCESS,
            unpack_from(hdr,
                        from_hex("20010002"
                                 "01"
                                 "02aabb")));
  ASSERT_FALSE(hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1().ext);
  ASSERT_TRUE(hdr == e2sm_dapp_fixtures::ch1_min());

  // An addition whose octets are missing.
  ASSERT_EQ(OCUDUASN_ERROR_DECODE_FAIL,
            unpack_from(hdr,
                        from_hex("20010002"
                                 "01"
                                 "02aa")));
}

TEST_F(e2sm_dapp_asn1_test, data_size_is_kept_as_its_own_value)
{
  // The codec carries data-size as the grammar has it. The service model checks it against the octet count.
  e2sm_dapp_ctrl_msg_s msg                              = e2sm_dapp_fixtures::cm1_small();
  msg.ric_ctrl_msg_formats.ctrl_msg_format1().data_size = 7;
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(pack_to(bytes, msg));
  ASSERT_EQ(from_hex("0000070002010203"), bytes);
  e2sm_dapp_ctrl_msg_s unpacked;
  ASSERT_EQ(OCUDUASN_SUCCESS, unpack_from(unpacked, bytes));
  ASSERT_EQ(7, unpacked.ric_ctrl_msg_formats.ctrl_msg_format1().data_size);
  ASSERT_EQ(3U, unpacked.ric_ctrl_msg_formats.ctrl_msg_format1().data.size());
}
