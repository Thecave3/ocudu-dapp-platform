// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief The decoders of what a Near-RT RIC sends survive mutations of valid PDUs.
///
/// Every decoder that reads octets received from a RIC (the E2AP PDU, and the E2SM-KPM, RC, LLC, DAPP and CCC
/// elements that it carries) is fed a few thousand mutations of valid encodings: inverted bits, random octets,
/// truncations, insertions and repeated runs. The decoder either refuses the input or decodes it; a decoded E2AP
/// PDU is packed again. The test checks nothing else: run under AddressSanitizer and UndefinedBehaviorSanitizer it
/// finds reads out of bounds and undefined behaviour on peer input. The seed of the generator is fixed, so a failure
/// reproduces.

#include "e2sm_dapp_golden.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_dapp/e2sm_dapp_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_llc/e2sm_llc_asn1_packer.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include <cstdlib>
#include <gtest/gtest.h>
#include <random>

using namespace ocudu;

namespace {

/// Reference encoding of an E2SM-LLC value: its name, its type and its octets.
struct llc_golden_vector {
  const char* name;
  const char* type;
  const char* hex;
};

const llc_golden_vector llc_golden_vectors[] = {
#include "e2sm_llc_golden.inc"
};

/// Number of mutated inputs that each ASN.1 decoder reads, spread evenly over its seeds. It keeps the test under a
/// few seconds in a Debug build with the sanitizers: a mutated length often makes the decoder build a long list.
constexpr unsigned nof_mutations = 500;

/// Number of mutated inputs that the E2SM-CCC JSON decoder reads, which is slower and has its own robustness test.
constexpr unsigned nof_json_mutations = 200;

/// Factor of the number of mutations, from the environment variable E2_MUTATION_SCALE (default 1), for a longer run
/// by hand. The inputs of a scale are a superset of those of a smaller scale.
unsigned scaled(unsigned count)
{
  const char* scale = std::getenv("E2_MUTATION_SCALE");
  return scale == nullptr ? count : count * std::max(1, std::atoi(scale));
}

std::vector<uint8_t> from_hex(std::string_view hex)
{
  std::vector<uint8_t> out(hex.size() / 2);
  asn1::octet_string_helper::hex_string_to_octets(out, hex);
  return out;
}

std::vector<uint8_t> to_vector(const byte_buffer& buf)
{
  return {buf.begin(), buf.end()};
}

byte_buffer to_buffer(const std::vector<uint8_t>& octets)
{
  return byte_buffer{byte_buffer::fallback_allocation_tag{}, span<const uint8_t>(octets)};
}

template <typename T>
std::vector<uint8_t> pack_asn1(const T& value)
{
  byte_buffer   buf;
  asn1::bit_ref bref(buf);
  if (asn1::pack(bref, value) != asn1::OCUDUASN_SUCCESS) {
    return {};
  }
  return to_vector(buf);
}

/// Appends a default element to an ASN.1 list and returns it.
template <typename List>
auto& append_item(List& list)
{
  list.resize(list.size() + 1);
  return list.back();
}

template <typename T>
std::vector<uint8_t> json_of(const T& value)
{
  nlohmann::ordered_json json;
  EXPECT_TRUE(asn1::openapi::to_json(json, value));
  const std::string text = json.dump();
  return {text.begin(), text.end()};
}

/// Mutates valid encodings with a generator of fixed seed.
class mutator
{
public:
  explicit mutator(uint32_t seed) : random(seed) {}

  std::vector<uint8_t> operator()(const std::vector<uint8_t>& seed)
  {
    std::vector<uint8_t> out    = seed;
    const unsigned       nof_op = 1 + below(3);
    for (unsigned op = 0; op != nof_op; ++op) {
      switch (below(6)) {
        case 0:
        case 1:
          // Invert one bit.
          if (not out.empty()) {
            out[below(out.size())] ^= static_cast<uint8_t>(1U << below(8));
          }
          break;
        case 2:
          // Replace an octet by a random or an extreme value.
          if (not out.empty()) {
            static constexpr uint8_t extremes[] = {0x00, 0x7f, 0x80, 0xff};
            out[below(out.size())]              = coin() ? static_cast<uint8_t>(random()) : extremes[below(4)];
          }
          break;
        case 3:
          // Truncate.
          out.resize(below(out.size() + 1));
          break;
        case 4:
          // Insert random octets.
          out.insert(out.begin() + below(out.size() + 1), 1 + below(4), static_cast<uint8_t>(random()));
          break;
        default:
          // Repeat a run of the encoding.
          if (not out.empty()) {
            const std::size_t    from = below(out.size());
            const std::size_t    len  = 1 + below(std::min<std::size_t>(16, out.size() - from));
            std::vector<uint8_t> run(out.begin() + from, out.begin() + from + len);
            out.insert(out.begin() + below(out.size() + 1), run.begin(), run.end());
          }
          break;
      }
    }
    return out;
  }

  bool coin() { return (random() & 1U) != 0; }

private:
  std::size_t below(std::size_t n) { return n == 0 ? 0 : random() % n; }

  std::mt19937 random;
};

/// RIC Control Request that carries the given header and message.
asn1::e2ap::ric_ctrl_request_s make_control(const std::vector<uint8_t>& hdr, const std::vector<uint8_t>& msg)
{
  asn1::e2ap::ric_ctrl_request_s req;
  req->ran_function_id = 1;
  if (req->ric_ctrl_hdr.resize(hdr.size())) {
    std::copy(hdr.begin(), hdr.end(), req->ric_ctrl_hdr.begin());
  }
  if (req->ric_ctrl_msg.resize(msg.size())) {
    std::copy(msg.begin(), msg.end(), req->ric_ctrl_msg.begin());
  }
  return req;
}

/// Seeds of a service model: what a RIC Subscription and a RIC Control carry.
struct e2sm_seeds {
  std::vector<std::vector<uint8_t>>                                  triggers;
  std::vector<std::vector<uint8_t>>                                  actions;
  std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> controls;
};

/// Feeds mutations of every seed to the decoders of the service model.
void mutate_e2sm(e2sm_handler& packer, const e2sm_seeds& seeds, uint32_t seed, unsigned count = nof_mutations)
{
  const std::size_t nof_seeds = seeds.triggers.size() + seeds.actions.size() + seeds.controls.size();
  ASSERT_NE(nof_seeds, 0);
  mutator mutate(seed);
  count = scaled(count);
  for (unsigned i = 0; i != count; ++i) {
    std::size_t index = i % nof_seeds;
    if (index < seeds.triggers.size()) {
      packer.handle_packed_event_trigger_definition(to_buffer(mutate(seeds.triggers[index])));
      continue;
    }
    index -= seeds.triggers.size();
    if (index < seeds.actions.size()) {
      packer.handle_packed_e2sm_action_definition(to_buffer(mutate(seeds.actions[index])));
      continue;
    }
    index -= seeds.actions.size();
    const auto& [hdr, msg] = seeds.controls[index];
    const bool mutate_hdr  = mutate.coin();
    packer.handle_packed_ric_control_request(
        make_control(mutate_hdr ? mutate(hdr) : hdr, mutate_hdr ? msg : mutate(msg)));
  }
}

/// E3 side of E2SM-DAPP with two dApps and no controls.
class silent_e3_bridge : public e2sm_dapp_e3_bridge
{
public:
  void                                   add_observer(e2sm_dapp_e3_observer& observer) override {}
  void                                   remove_observer(e2sm_dapp_e3_observer& observer) override {}
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override { return {{7, {1, 2}}, {9, {10}}}; }
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override {}
};

class e2_decoder_mutation_test : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ocudulog::fetch_basic_logger("ASN1").set_level(ocudulog::basic_levels::none);
    for (const char* name : {"E2SM-KPM", "E2SM-RC", "E2SM-LLC", "E2SM-DAPP", "E2SM-CCC", "TEST"}) {
      ocudulog::fetch_basic_logger(name).set_level(ocudulog::basic_levels::none);
    }
    ocudulog::init();
  }

  void TearDown() override { ocudulog::flush(); }

  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("TEST");
};

} // namespace

TEST_F(e2_decoder_mutation_test, e2ap_pdu)
{
  std::vector<e2_message> messages;
  messages.push_back(generate_e2_setup_request_message("1.3.6.1.4.1.53148.1.2.2.2"));
  messages.push_back(generate_e2_setup_response(1));
  messages.push_back(generate_e2_setup_failure(1));
  messages.push_back(generate_e2_removal_response(1));
  messages.push_back(generate_e2_removal_failure(1));
  messages.push_back(generate_ric_control_request(logger, 2, 6, 1, 50));
  messages.push_back(generate_ric_control_request_style3_action1(logger, {0x00, 0xf1, 0x10}, {{0x00, 0xf1, 0x10}}));

  // A RIC Subscription Request with one REPORT action.
  std::vector<std::vector<uint8_t>> seeds = {{0x00, 0x08, 0x40, 0x2b, 0x00, 0x00, 0x03, 0x00, 0x1d, 0x00, 0x05, 0x00,
                                              0x00, 0x7b, 0x00, 0x15, 0x00, 0x05, 0x00, 0x02, 0x00, 0x01, 0x00, 0x1e,
                                              0x00, 0x15, 0x00, 0x04, 0x01, 0x02, 0x03, 0x04, 0x00, 0x00, 0x13, 0x40,
                                              0x0a, 0x60, 0x01, 0x00, 0x04, 0x01, 0x02, 0x03, 0x04, 0x02, 0x00}};
  for (const e2_message& message : messages) {
    seeds.push_back(pack_asn1(message.pdu));
    ASSERT_FALSE(seeds.back().empty()) << "message " << seeds.size() - 1;
  }

  mutator mutate(0xe2a90001U);
  for (unsigned i = 0, e = scaled(nof_mutations); i != e; ++i) {
    const byte_buffer      input = to_buffer(mutate(seeds[i % seeds.size()]));
    asn1::cbit_ref         bref(input);
    asn1::e2ap::e2ap_pdu_c pdu;
    if (asn1::unpack(pdu, bref) == asn1::OCUDUASN_SUCCESS) {
      byte_buffer   repacked;
      asn1::bit_ref out(repacked);
      static_cast<void>(asn1::pack(out, pdu));
    }
  }
}

TEST_F(e2_decoder_mutation_test, e2sm_kpm)
{
  dummy_e2sm_kpm_du_meas_provider meas_provider;
  e2sm_kpm_asn1_packer            packer(meas_provider);

  e2sm_seeds                                      seeds;
  asn1::e2sm::e2sm_kpm_event_trigger_definition_s trigger;
  trigger.event_definition_formats.set_event_definition_format1().report_period = 1000;
  seeds.triggers.push_back(pack_asn1(trigger));

  asn1::e2sm::meas_info_item_s item;
  item.meas_type.set_meas_name().from_string("DRB.UEThpDl");
  asn1::e2sm::label_info_item_s label{};
  label.meas_label.no_label_present = true;
  label.meas_label.no_label         = asn1::e2sm::meas_label_s::no_label_opts::true_value;
  item.label_info_list.push_back(label);

  asn1::e2sm::e2sm_kpm_action_definition_s style1;
  style1.ric_style_type = 1;
  auto& f1              = style1.action_definition_formats.set_action_definition_format1();
  f1.granul_period      = 100;
  f1.meas_info_list.push_back(item);
  seeds.actions.push_back(pack_asn1(style1));

  asn1::e2sm::e2sm_kpm_action_definition_s style2;
  style2.ric_style_type           = 2;
  auto& f2                        = style2.action_definition_formats.set_action_definition_format2();
  f2.ue_id.set_gnb_du_ue_id()     = generate_ueid_gnb_du(31);
  f2.subscript_info.granul_period = 100;
  f2.subscript_info.meas_info_list.push_back(item);
  seeds.actions.push_back(pack_asn1(style2));

  asn1::e2sm::e2sm_kpm_action_definition_s style3;
  style3.ric_style_type           = 3;
  auto&                        f3 = style3.action_definition_formats.set_action_definition_format3();
  asn1::e2sm::meas_cond_item_s cond;
  cond.meas_type.set_meas_name().from_string("DRB.UEThpDl");
  asn1::e2sm::matching_cond_item_s matching;
  asn1::e2sm::test_cond_info_s     test_cond;
  test_cond.test_type.set_ul_r_srp().value           = asn1::e2sm::test_cond_type_c::ul_r_srp_opts::true_value;
  test_cond.test_expr_present                        = true;
  test_cond.test_expr                                = asn1::e2sm::test_cond_expression_opts::greaterthan;
  test_cond.test_value_present                       = true;
  test_cond.test_value.set_value_int()               = -110;
  matching.matching_cond_choice.set_test_cond_info() = test_cond;
  cond.matching_cond.push_back(matching);
  f3.meas_cond_list.push_back(cond);
  f3.granul_period = 100;
  seeds.actions.push_back(pack_asn1(style3));

  mutate_e2sm(packer, seeds, 0xe2a90002U);
}

TEST_F(e2_decoder_mutation_test, e2sm_rc)
{
  e2sm_rc_asn1_packer packer;

  e2sm_seeds seeds;
  for (const e2_message& message :
       {generate_ric_control_request(logger, 2, 6, 1, 50),
        generate_ric_control_request_style3_action1(logger, {0x00, 0xf1, 0x10}, {{0x00, 0xf1, 0x10}}),
        generate_ric_control_request_rc(logger, 1, 2, {{1, make_int_ran_param_value(5)}})}) {
    const auto& req = message.pdu.init_msg().value.ric_ctrl_request();
    seeds.controls.emplace_back(std::vector<uint8_t>(req->ric_ctrl_hdr.begin(), req->ric_ctrl_hdr.end()),
                                std::vector<uint8_t>(req->ric_ctrl_msg.begin(), req->ric_ctrl_msg.end()));
  }

  asn1::e2sm::e2sm_rc_event_trigger_s trigger;
  auto&                               format3 = trigger.ric_event_trigger_formats.set_event_trigger_format3();
  asn1::e2sm::e2sm_rc_event_trigger_format3_item_s change;
  change.ric_event_trigger_condition_id = 1;
  change.e2_node_info_change_id         = 1;
  format3.e2_node_info_change_list.push_back(change);
  seeds.triggers.push_back(pack_asn1(trigger));

  mutate_e2sm(packer, seeds, 0xe2a90003U);
}

TEST_F(e2_decoder_mutation_test, e2sm_llc)
{
  llc::service_config config;
  config.slot_control = std::make_shared<llc::scripted_control_plane>();
  llc::cell_config cell;
  cell.plmn = {0x00, 0xf1, 0x10};
  cell.nci  = 0x00066c001ULL;
  config.cells.push_back(cell);
  e2sm_llc_asn1_packer packer(llc::create_llc_service(std::move(config)), true);

  e2sm_seeds                        seeds;
  std::vector<std::vector<uint8_t>> headers;
  std::vector<std::vector<uint8_t>> messages;
  for (const auto& vector : llc_golden_vectors) {
    const std::string_view type = vector.type;
    if (type == "E2SM-LLC-EventTrigger") {
      seeds.triggers.push_back(from_hex(vector.hex));
    } else if (type == "E2SM-LLC-ActionDefinition") {
      seeds.actions.push_back(from_hex(vector.hex));
    } else if (type == "E2SM-LLC-ControlHeader") {
      headers.push_back(from_hex(vector.hex));
    } else if (type == "E2SM-LLC-ControlMessage") {
      messages.push_back(from_hex(vector.hex));
    }
  }
  ASSERT_FALSE(headers.empty());
  for (const auto& msg : messages) {
    seeds.controls.emplace_back(headers.front(), msg);
  }

  mutate_e2sm(packer, seeds, 0xe2a90004U);
}

TEST_F(e2_decoder_mutation_test, e2sm_dapp)
{
  silent_e3_bridge      bridge;
  e2sm_dapp_asn1_packer packer(bridge);

  e2sm_seeds                        seeds;
  std::vector<std::vector<uint8_t>> headers;
  std::vector<std::vector<uint8_t>> messages;
  for (const auto& vector : libe3_e2sm_dapp_test::golden_vectors) {
    const std::string_view name = vector.name;
    if (name.substr(0, 3) == "et_") {
      seeds.triggers.push_back(from_hex(vector.hex));
    } else if (name.substr(0, 3) == "ad_") {
      seeds.actions.push_back(from_hex(vector.hex));
    } else if (name.substr(0, 3) == "ch1") {
      headers.push_back(from_hex(vector.hex));
    } else if (name.substr(0, 3) == "cm1") {
      messages.push_back(from_hex(vector.hex));
    }
  }
  ASSERT_FALSE(headers.empty());
  for (const auto& hdr : headers) {
    for (const auto& msg : messages) {
      seeds.controls.emplace_back(hdr, msg);
    }
  }

  mutate_e2sm(packer, seeds, 0xe2a90005U);
}

TEST_F(e2_decoder_mutation_test, e2sm_ccc_json)
{
  using namespace asn1::e2sm_ccc;
  e2sm_ccc_asn1_packer packer;

  auto set_cell = [](cell_global_id_c& id) {
    nr_cgi_s& cgi           = id.set_nr_cgi();
    cgi.plmn_id.mcc_present = true;
    cgi.plmn_id.mcc.from_string("001");
    cgi.plmn_id.mnc_present = true;
    cgi.plmn_id.mnc.from_string("01");
    cgi.nr_cell_id.from_number(6733824);
  };

  e2sm_seeds seeds;

  ric_event_trigger_definition_s change;
  auto& entry = append_item(change.event_trigger_definition_format.set_event_trigger_definition_format2()
                                .list_of_cell_level_cfg_structures_for_event_trigger);
  entry.cell_global_id_present = true;
  set_cell(entry.cell_global_id);
  auto& trigger_structure = append_item(entry.list_of_ran_cfg_structures_for_event_trigger);
  trigger_structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  append_item(trigger_structure.list_of_attributes).from_string("rRMPolicyMaxRatio");
  seeds.triggers.push_back(json_of(change));

  ric_event_trigger_definition_s periodic;
  periodic.event_trigger_definition_format.set_event_trigger_definition_format3().period = 100;
  seeds.triggers.push_back(json_of(periodic));

  ric_action_definition_s action;
  action.ric_style_type = 2;
  auto& adf_entry       = append_item(
      action.action_definition_format.set_action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf);
  adf_entry.cell_global_id_present = true;
  set_cell(adf_entry.cell_global_id);
  auto& adf_structure             = append_item(adf_entry.list_of_cell_level_ran_cfg_structures_for_adf);
  adf_structure.report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::all;
  adf_structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  append_item(adf_structure.list_of_attributes).attribute_name.from_string("rRMPolicyMaxRatio");
  seeds.actions.push_back(json_of(action));

  ric_ctrl_hdr_s hdr;
  hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
  ric_ctrl_msg_s msg;
  auto&          ctrl_cell = append_item(msg.ctrl_msg_format.set_ctrl_msg_format2().list_of_cells_ctrl);
  set_cell(ctrl_cell.cell_global_id);
  auto& ctrl_structure = append_item(ctrl_cell.list_of_cfg_structures);
  ctrl_structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  auto& policy = ctrl_structure.new_values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio();
  policy.rrm_policy_max_ratio_present     = true;
  policy.rrm_policy_max_ratio             = 75;
  ctrl_structure.old_values_of_attributes = ctrl_structure.new_values_of_attributes;
  seeds.controls.emplace_back(json_of(hdr), json_of(msg));

  mutate_e2sm(packer, seeds, 0xe2a90006U, nof_json_mutations);
}
