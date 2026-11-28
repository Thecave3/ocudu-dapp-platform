// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_impl.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_node_info_report.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_query.h"
#include "tests/test_doubles/f1ap/f1ap_test_messages.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/f1ap/f1ap_ies.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace asn1::e2sm;

namespace {

const nr_cell_identity cell_a = nr_cell_identity::create(gnb_id_t{411, 22}, 1U).value();
const nr_cell_identity cell_b = nr_cell_identity::create(gnb_id_t{411, 22}, 2U).value();

byte_buffer packed_f1_setup_request(const std::vector<nr_cell_identity>& ncis)
{
  std::vector<test_helpers::served_cell_item_info> cells;
  for (unsigned i = 0; i != ncis.size(); ++i) {
    test_helpers::served_cell_item_info info;
    info.nci = ncis[i];
    info.pci = 10 + i;
    cells.push_back(info);
  }
  const f1ap_message msg = test_helpers::generate_f1_setup_request(int_to_gnb_du_id(0x11), cells);
  byte_buffer        buffer;
  asn1::bit_ref      bref(buffer);
  EXPECT_EQ(asn1::pack(bref, msg.pdu), asn1::OCUDUASN_SUCCESS);
  return buffer;
}

e2sm_rc_cell_info make_cell(nr_cell_identity nci, uint8_t mib)
{
  e2sm_rc_cell_info cell;
  cell.nr_cgi           = nr_cell_global_id_t{plmn_identity::test_value(), nci};
  cell.served_cell_info = {1, 2, 3, static_cast<uint8_t>(nci.value())};
  cell.mib              = {mib, 0, 0x0c};
  return cell;
}

cgi_c make_cgi(nr_cell_identity nci)
{
  cgi_c      cgi;
  auto&      nr_cgi = cgi.set_nr_cgi();
  const auto bytes  = plmn_identity::test_value().to_bytes();
  std::copy(bytes.begin(), bytes.end(), nr_cgi.plmn_id.begin());
  nr_cgi.nr_cell_id.from_number(nci.value());
  return cgi;
}

/// Event trigger format 3 with one E2 Node Information Change per entry: condition, change and an optional cell.
byte_buffer make_trigger(const std::vector<std::tuple<uint32_t, uint16_t, std::optional<nr_cell_identity>>>& changes)
{
  e2sm_rc_event_trigger_s trigger;
  auto&                   format3 = trigger.ric_event_trigger_formats.set_event_trigger_format3();
  for (const auto& [condition, change, cell] : changes) {
    e2sm_rc_event_trigger_format3_item_s item;
    item.ric_event_trigger_condition_id = condition;
    item.e2_node_info_change_id         = change;
    if (cell.has_value()) {
      item.associated_cell_info_present = true;
      event_trigger_cell_info_item_s cell_item;
      cell_item.event_trigger_cell_id                                      = 1;
      cell_item.cell_type.set_cell_type_choice_individual().cell_global_id = make_cgi(*cell);
      item.associated_cell_info.cell_info_list.push_back(cell_item);
    }
    format3.e2_node_info_change_list.push_back(item);
  }
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, trigger), asn1::OCUDUASN_SUCCESS);
  return buffer;
}

byte_buffer make_action(const std::vector<uint64_t>& params, int64_t style = 3)
{
  e2sm_rc_action_definition_s action;
  action.ric_style_type = style;
  auto& format1         = action.ric_action_definition_formats.set_action_definition_format1();
  for (uint64_t id : params) {
    e2sm_rc_action_definition_format1_item_s item;
    item.ran_param_id = id;
    format1.ran_p_to_be_reported_list.push_back(item);
  }
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, action), asn1::OCUDUASN_SUCCESS);
  return buffer;
}

asn1::e2ap::ric_action_to_be_setup_item_s make_ric_action(const byte_buffer& definition)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id   = 1;
  action.ric_action_type = asn1::e2ap::ric_action_type_e::report;
  EXPECT_TRUE(action.ric_action_definition.resize(definition.length()));
  std::copy(definition.begin(), definition.end(), action.ric_action_definition.begin());
  return action;
}

/// Indication of the node, decoded.
struct decoded_indication {
  uint32_t                  condition_id;
  e2sm_rc_ind_msg_format3_s message;
};

class capture_sender : public e2sm_indication_sender
{
public:
  explicit capture_sender(std::vector<decoded_indication>& out_) : out(out_) {}

  void send_report(const byte_buffer& ind_hdr, const byte_buffer& ind_msg) override
  {
    e2sm_rc_ind_hdr_s header;
    e2sm_rc_ind_msg_s message;
    asn1::cbit_ref    hdr_ref(ind_hdr);
    asn1::cbit_ref    msg_ref(ind_msg);
    ASSERT_EQ(asn1::unpack(header, hdr_ref), asn1::OCUDUASN_SUCCESS);
    ASSERT_EQ(asn1::unpack(message, msg_ref), asn1::OCUDUASN_SUCCESS);
    ASSERT_TRUE(header.ric_ind_hdr_formats.ind_hdr_format1().ric_event_trigger_condition_id_present);
    out.push_back({header.ric_ind_hdr_formats.ind_hdr_format1().ric_event_trigger_condition_id,
                   message.ric_ind_msg_formats.ind_msg_format3()});
  }

private:
  std::vector<decoded_indication>& out;
};

uint64_t nci_of(const e2sm_rc_ind_msg_format3_item_s& item)
{
  return item.cell_global_id.nr_cgi().nr_cell_id.to_number();
}

class e2sm_rc_node_info_test : public ::testing::Test
{
protected:
  void SetUp() override { ocudulog::init(); }
  void TearDown() override { ocudulog::flush(); }

  /// Admits and starts an action of REPORT style 3 on the RAN function.
  std::unique_ptr<e2sm_report_service> start(const byte_buffer& trigger, const byte_buffer& action)
  {
    EXPECT_TRUE(rc.action_supported(make_ric_action(action), trigger));
    auto service = rc.get_e2sm_report_service(action, trigger);
    EXPECT_NE(service, nullptr);
    if (service != nullptr) {
      EXPECT_TRUE(service->start_event_driven_reports(std::make_unique<capture_sender>(reports)));
    }
    return service;
  }

  ocudulog::basic_logger&                   logger = ocudulog::fetch_basic_logger("TEST");
  manual_task_worker                        worker{64};
  std::shared_ptr<e2sm_rc_node_info_source> source = std::make_shared<e2sm_rc_node_info_source>();
  e2sm_rc_asn1_packer                       packer;
  e2sm_rc_impl                              rc{logger, packer};
  std::vector<decoded_indication>           reports;
};

} // namespace

TEST_F(e2sm_rc_node_info_test, the_source_reads_the_served_cells_of_an_f1_setup_request)
{
  ASSERT_TRUE(source->update_from_f1_setup_request(packed_f1_setup_request({cell_a, cell_b})));
  const auto cells = source->cells();
  ASSERT_EQ(cells.size(), 2U);
  EXPECT_EQ(cells[0].nr_cgi, (nr_cell_global_id_t{plmn_identity::test_value(), cell_a}));
  EXPECT_EQ(cells[1].nr_cgi, (nr_cell_global_id_t{plmn_identity::test_value(), cell_b}));
  // The MIB of the gNB-DU System Information.
  EXPECT_EQ(cells[0].mib, (std::vector<uint8_t>{0x02, 0x00, 0x0c}));
  // The Served Cell Information decodes as F1AP and is the one of the cell.
  for (unsigned i = 0; i != 2; ++i) {
    asn1::f1ap::served_cell_info_s served;
    byte_buffer                    octets = byte_buffer::create(cells[i].served_cell_info).value();
    asn1::cbit_ref                 bref(octets);
    ASSERT_EQ(asn1::unpack(served, bref), asn1::OCUDUASN_SUCCESS);
    EXPECT_EQ(served.nr_pci, 10 + i);
    EXPECT_EQ(served.nr_cgi.nr_cell_id.to_number(), cells[i].nr_cgi.nci.value());
  }

  // A PDU that is not an F1 SETUP REQUEST leaves the cells as they are.
  EXPECT_FALSE(source->update_from_f1_setup_request(byte_buffer::create({0x00, 0x01}).value()));
  EXPECT_EQ(source->cells().size(), 2U);
}

TEST_F(e2sm_rc_node_info_test, the_source_reports_added_changed_and_deleted_cells_once)
{
  std::vector<e2sm_rc_node_info_change> changes;
  const uint64_t                        id =
      source->add_listener([&changes](const e2sm_rc_node_info_change& change) { changes.push_back(change); });
  ASSERT_NE(id, 0U);

  source->update({make_cell(cell_a, 1), make_cell(cell_b, 1)});
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(changes[0].changed.size(), 2U);
  EXPECT_TRUE(changes[0].deleted.empty());

  // The same cells are no change.
  source->update({make_cell(cell_a, 1), make_cell(cell_b, 1)});
  EXPECT_EQ(changes.size(), 1U);

  // Cell A changes its MIB and cell B goes.
  source->update({make_cell(cell_a, 2)});
  ASSERT_EQ(changes.size(), 2U);
  ASSERT_EQ(changes[1].changed.size(), 1U);
  EXPECT_EQ(changes[1].changed[0], make_cell(cell_a, 2));
  ASSERT_EQ(changes[1].deleted.size(), 1U);
  EXPECT_EQ(changes[1].deleted[0].nci, cell_b);

  source->remove_listener(id);
  source->update({});
  EXPECT_EQ(changes.size(), 2U);
}

TEST_F(e2sm_rc_node_info_test, the_ran_function_definition_advertises_report_style_3_only_with_a_source)
{
  const auto unpack_definition = [](e2sm_rc_asn1_packer& p) {
    e2sm_rc_ran_function_definition_s definition;
    auto                              octets = p.pack_ran_function_description();
    asn1::cbit_ref                    bref(octets);
    EXPECT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
    return definition;
  };
  EXPECT_FALSE(unpack_definition(packer).ran_function_definition_report_present);
  EXPECT_FALSE(unpack_definition(packer).ran_function_definition_event_trigger_present);
  // Without a report style, no event trigger is served.
  EXPECT_EQ(packer.handle_packed_event_trigger_definition(make_trigger({{1, 1, {}}})).ric_service_type,
            e2sm_event_trigger_definition::UNKNOWN);

  packer.add_report_style(e2sm_rc_node_info_report_style(), e2sm_rc_node_info_event_trigger_style());
  const auto definition = unpack_definition(packer);
  ASSERT_TRUE(definition.ran_function_definition_report_present);
  ASSERT_EQ(definition.ran_function_definition_report.ric_report_style_list.size(), 1U);
  const auto& style = definition.ran_function_definition_report.ric_report_style_list[0];
  EXPECT_EQ(style.ric_report_style_type, 3);
  EXPECT_EQ(style.ric_report_style_name.to_string(), "E2 Node Information");
  EXPECT_EQ(style.ric_supported_event_trigger_style_type, 3);
  EXPECT_EQ(style.ric_report_action_format_type, 1);
  EXPECT_EQ(style.ric_ind_hdr_format_type, 1);
  EXPECT_EQ(style.ric_ind_msg_format_type, 3);
  ASSERT_EQ(style.ran_report_params_list.size(), 2U);
  EXPECT_EQ(style.ran_report_params_list[0].ran_param_id, 1U);
  EXPECT_EQ(style.ran_report_params_list[1].ran_param_id, 2U);
  ASSERT_TRUE(definition.ran_function_definition_event_trigger_present);
  ASSERT_EQ(definition.ran_function_definition_event_trigger.ric_event_trigger_style_list.size(), 1U);
  EXPECT_EQ(
      definition.ran_function_definition_event_trigger.ric_event_trigger_style_list[0].ric_event_trigger_format_type,
      3);

  // The trigger of the style is an event, not a period.
  const auto trigger = packer.handle_packed_event_trigger_definition(make_trigger({{1, 1, {}}}));
  EXPECT_EQ(trigger.ric_service_type, e2sm_event_trigger_definition::REPORT);
  EXPECT_TRUE(trigger.event_driven);
}

TEST_F(e2sm_rc_node_info_test, a_subscription_receives_the_cells_then_their_changes)
{
  rc.set_node_info_source(source, worker);
  source->update({make_cell(cell_a, 1), make_cell(cell_b, 1)});

  auto service = start(make_trigger({{7, 1, {}}, {8, 2, {}}}), make_action({1, 2}));
  ASSERT_NE(service, nullptr);
  // The first report waits for the E2 executor, which sends the RIC Subscription Response before.
  EXPECT_TRUE(reports.empty());
  worker.run_pending_tasks();
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].condition_id, 7U);
  ASSERT_EQ(reports[0].message.cell_info_list.size(), 2U);
  for (const auto& item : reports[0].message.cell_info_list) {
    const e2sm_rc_cell_info expected = make_cell(nci_of(item) == cell_a.value() ? cell_a : cell_b, 1);
    EXPECT_EQ(std::vector<uint8_t>(item.cell_context_info.begin(), item.cell_context_info.end()),
              expected.served_cell_info);
    EXPECT_EQ(std::vector<uint8_t>(item.mib.begin(), item.mib.end()), expected.mib);
    EXPECT_FALSE(item.cell_deleted_present);
  }

  // Cell A changes and cell B goes: one report per condition.
  reports.clear();
  source->update({make_cell(cell_a, 5)});
  worker.run_pending_tasks();
  ASSERT_EQ(reports.size(), 2U);
  EXPECT_EQ(reports[0].condition_id, 7U);
  ASSERT_EQ(reports[0].message.cell_info_list.size(), 1U);
  EXPECT_EQ(nci_of(reports[0].message.cell_info_list[0]), cell_a.value());
  EXPECT_EQ(reports[0].message.cell_info_list[0].mib[0], 5);
  EXPECT_EQ(reports[1].condition_id, 8U);
  ASSERT_EQ(reports[1].message.cell_info_list.size(), 1U);
  EXPECT_EQ(nci_of(reports[1].message.cell_info_list[0]), cell_b.value());
  EXPECT_TRUE(reports[1].message.cell_info_list[0].cell_deleted_present);
  EXPECT_TRUE(reports[1].message.cell_info_list[0].cell_deleted);
  EXPECT_EQ(reports[1].message.cell_info_list[0].cell_context_info.size(), 0U);

  // Once the subscription ends, nothing is reported.
  service.reset();
  reports.clear();
  source->update({make_cell(cell_a, 6)});
  worker.run_pending_tasks();
  EXPECT_TRUE(reports.empty());
}

TEST_F(e2sm_rc_node_info_test, a_subscription_before_the_f1_setup_receives_the_cells_of_the_f1_setup)
{
  rc.set_node_info_source(source, worker);
  auto service = start(make_trigger({{3, 1, {}}}), make_action({1}));
  worker.run_pending_tasks();
  EXPECT_TRUE(reports.empty());

  ASSERT_TRUE(source->update_from_f1_setup_request(packed_f1_setup_request({cell_a})));
  worker.run_pending_tasks();
  ASSERT_EQ(reports.size(), 1U);
  ASSERT_EQ(reports[0].message.cell_info_list.size(), 1U);
  EXPECT_EQ(nci_of(reports[0].message.cell_info_list[0]), cell_a.value());
  EXPECT_GT(reports[0].message.cell_info_list[0].cell_context_info.size(), 0U);
}

TEST_F(e2sm_rc_node_info_test, an_associated_cell_selects_the_cells_reported)
{
  rc.set_node_info_source(source, worker);
  source->update({make_cell(cell_a, 1), make_cell(cell_b, 1)});
  auto service = start(make_trigger({{1, 1, cell_b}}), make_action({1}));
  worker.run_pending_tasks();
  ASSERT_EQ(reports.size(), 1U);
  ASSERT_EQ(reports[0].message.cell_info_list.size(), 1U);
  EXPECT_EQ(nci_of(reports[0].message.cell_info_list[0]), cell_b.value());

  // A change of the other cell is not reported.
  reports.clear();
  source->update({make_cell(cell_a, 2), make_cell(cell_b, 1)});
  worker.run_pending_tasks();
  EXPECT_TRUE(reports.empty());
}

TEST_F(e2sm_rc_node_info_test, what_the_du_does_not_serve_is_not_admitted)
{
  const byte_buffer cell_changes = make_trigger({{1, 1, {}}});
  // A node without a source serves no REPORT style.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1})), cell_changes));
  EXPECT_EQ(rc.get_e2sm_report_service(make_action({1}), cell_changes), nullptr);

  rc.set_node_info_source(source, worker);
  EXPECT_TRUE(rc.action_supported(make_ric_action(make_action({1})), cell_changes));
  // A change that the DU does not report: a neighbour relation change, or another identifier.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1})), make_trigger({{1, 3, {}}})));
  // The Neighbour Relation Table, which the DU does not have.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1, 3})), cell_changes));
  // A deletion is reported with the Cell Deleted parameter.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1})), make_trigger({{1, 2, {}}})));
  EXPECT_TRUE(rc.action_supported(make_ric_action(make_action({2})), make_trigger({{1, 2, {}}})));
  // Another REPORT style.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1}, 4)), cell_changes));
  // An event trigger that does not decode as format 3.
  EXPECT_FALSE(rc.action_supported(make_ric_action(make_action({1})), byte_buffer::create({0xff, 0xff}).value()));
}

// QUERY style 1, E2 Node Information.

namespace {

template <typename T>
std::vector<uint8_t> pack_vector(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, value), asn1::OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

std::vector<uint8_t> make_query_header(int64_t style, bool with_ue = false)
{
  e2sm_rc_query_hdr_s header;
  auto&               format1 = header.ric_query_hdr_formats.query_hdr_format1();
  format1.ric_style_type      = style;
  if (with_ue) {
    format1.associated_ue_info_present = true;
    associated_ue_info_item_s item;
    item.ue_type.set_ue_type_choice_individual().ue_id.set_gnb_du_ue_id().gnb_cu_ue_f1ap_id = 4;
    format1.associated_ue_info.associated_ue_info_list.push_back(item);
  }
  return pack_vector(header);
}

std::vector<uint8_t> make_query_definition(const std::vector<uint64_t>& params)
{
  e2sm_rc_query_definition_s definition;
  for (uint64_t id : params) {
    e2sm_rc_query_definition_format1_item_s item;
    item.ran_param_id = id;
    definition.ric_query_definition_formats.query_request_format1().ran_p_list.push_back(item);
  }
  return pack_vector(definition);
}

} // namespace

TEST_F(e2sm_rc_node_info_test, query_header_definition_and_outcome_round_trip)
{
  // Header format 1 with a UE, definition format 1 and outcome formats 1 and 2 decode to what was encoded.
  const auto  header_octets = make_query_header(2, true);
  std::string detail;
  const auto  header = e2sm_rc_read_query_header(header_octets, detail);
  ASSERT_TRUE(header.has_value()) << detail;
  EXPECT_EQ(header->ric_style_type, 2);
  ASSERT_TRUE(header->associated_ue_info_present);
  e2sm_rc_query_hdr_s again;
  again.ric_query_hdr_formats.query_hdr_format1() = *header;
  EXPECT_EQ(pack_vector(again), header_octets);

  e2sm_rc_query_outcome_s outcome1;
  auto&                   cell = outcome1.ric_query_outcome_formats.set_query_outcome_format1().cell_info_list;
  cell.resize(1);
  cell[0].cell_global_id = make_cgi(cell_a);
  cell[0].ran_p_list.resize(1);
  cell[0].ran_p_list[0].ran_param_id                                                                   = 1;
  cell[0].ran_p_list[0].ran_param_value_type_present                                                   = true;
  cell[0].ran_p_list[0].ran_param_value_type.set_ran_p_choice_elem_false().ran_param_value_present     = true;
  cell[0].ran_p_list[0].ran_param_value_type.ran_p_choice_elem_false().ran_param_value.set_value_int() = 5;
  e2sm_rc_query_outcome_s outcome2;
  auto&                   ue = outcome2.ric_query_outcome_formats.set_query_outcome_format2().ue_info_list;
  ue.resize(1);
  ue[0].ue_id.set_gnb_du_ue_id().gnb_cu_ue_f1ap_id = 7;
  ue[0].ue_filt_id_present                         = true;
  ue[0].ue_filt_id                                 = 3;
  for (const auto* outcome : {&outcome1, &outcome2}) {
    const auto              octets = pack_vector(*outcome);
    e2sm_rc_query_outcome_s decoded;
    byte_buffer             buffer = byte_buffer::create(octets).value();
    asn1::cbit_ref          bref(buffer);
    ASSERT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
    EXPECT_EQ(pack_vector(decoded), octets);
    EXPECT_EQ(decoded.ric_query_outcome_formats.type().value, outcome->ric_query_outcome_formats.type().value);
  }
  e2sm_rc_query_definition_s definition;
  const auto                 definition_octets = make_query_definition({1, 3, 6});
  byte_buffer                buffer            = byte_buffer::create(definition_octets).value();
  asn1::cbit_ref             bref(buffer);
  ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
  EXPECT_EQ(definition.ric_query_definition_formats.query_request_format1().ran_p_list.size(), 3U);
  EXPECT_EQ(pack_vector(definition), definition_octets);
}

TEST_F(e2sm_rc_node_info_test, the_ran_function_definition_advertises_query_style_1)
{
  // The packer serves no query until the DU adds the style of its source.
  e2sm_rc_ran_function_definition_s definition;
  {
    auto           octets = packer.pack_ran_function_description();
    asn1::cbit_ref bref(octets);
    ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
    EXPECT_FALSE(definition.ran_function_definition_query.is_present());
  }
  EXPECT_FALSE(rc.serves_queries());
  packer.add_query_style(e2sm_rc_node_info_query_style());
  rc.set_node_info_source(source, worker);
  rc.set_node_info_query(true);
  EXPECT_TRUE(rc.serves_queries());

  auto           octets = packer.pack_ran_function_description();
  asn1::cbit_ref bref(octets);
  ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
  ASSERT_TRUE(definition.ran_function_definition_query.is_present());
  const auto& styles = definition.ran_function_definition_query->ric_query_style_list;
  ASSERT_EQ(styles.size(), 1U);
  EXPECT_EQ(styles[0].ric_query_style_type, 1);
  EXPECT_EQ(styles[0].ric_query_style_name.to_string(), "E2 Node Information");
  EXPECT_EQ(styles[0].ric_query_hdr_format_type, 1);
  EXPECT_EQ(styles[0].ric_query_definition_format_type, 1);
  EXPECT_EQ(styles[0].ric_query_outcome_format_type, 1);
  ASSERT_EQ(styles[0].ran_query_params_list.size(), 1U);
  EXPECT_EQ(styles[0].ran_query_params_list[0].ran_param_id, 1U);
  EXPECT_EQ(styles[0].ran_query_params_list[0].ran_param_name.to_string(), "Cell Context Information");
}

TEST_F(e2sm_rc_node_info_test, the_e2_node_information_query_lists_the_served_cells)
{
  rc.set_node_info_source(source, worker);
  rc.set_node_info_query(true);
  source->update({make_cell(cell_a, 1), make_cell(cell_b, 1)});

  std::optional<e2sm_query_answer> answer;
  rc.handle_ric_query(make_query_header(1), make_query_definition({1}), [&answer](e2sm_query_answer value) {
    answer = std::move(value);
  });
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->success) << answer->detail;
  e2sm_rc_query_outcome_s outcome;
  byte_buffer             buffer = byte_buffer::create(answer->outcome).value();
  asn1::cbit_ref          bref(buffer);
  ASSERT_EQ(asn1::unpack(outcome, bref), asn1::OCUDUASN_SUCCESS);
  ASSERT_EQ(outcome.ric_query_outcome_formats.type().value,
            e2sm_rc_query_outcome_s::ric_query_outcome_formats_c_::types_opts::query_outcome_format1);
  const auto& cells = outcome.ric_query_outcome_formats.query_outcome_format1().cell_info_list;
  ASSERT_EQ(cells.size(), 2U);
  for (unsigned i = 0; i != 2; ++i) {
    const nr_cell_identity nci = i == 0 ? cell_a : cell_b;
    EXPECT_EQ(cells[i].cell_global_id.nr_cgi().nr_cell_id.to_number(), nci.value());
    EXPECT_FALSE(cells[i].neighbour_relation_table_present);
    ASSERT_EQ(cells[i].ran_p_list.size(), 1U);
    EXPECT_EQ(cells[i].ran_p_list[0].ran_param_id, 1U);
    const auto& value = cells[i].ran_p_list[0].ran_param_value_type.ran_p_choice_elem_false().ran_param_value;
    EXPECT_EQ(std::vector<uint8_t>(value.value_oct_s().begin(), value.value_oct_s().end()),
              make_cell(nci, 1).served_cell_info);
  }
}

TEST_F(e2sm_rc_node_info_test, queries_that_the_du_cannot_answer_are_refused_with_their_cause)
{
  rc.set_node_info_source(source, worker);
  rc.set_node_info_query(true);
  const auto refusal = [this](const std::vector<uint8_t>& header, const std::vector<uint8_t>& definition) {
    std::optional<e2sm_query_answer> answer;
    rc.handle_ric_query(header, definition, [&answer](e2sm_query_answer value) { answer = std::move(value); });
    EXPECT_TRUE(answer.has_value());
    if (not answer.has_value() or answer->success) {
      ADD_FAILURE() << "the query is answered";
      return asn1::e2ap::cause_ric_request_e::nulltype;
    }
    EXPECT_EQ(answer->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
    return answer->cause.ric_request().value;
  };

  // Before the F1 Setup the DU serves no cell: the outcome would have none.
  EXPECT_EQ(refusal(make_query_header(1), make_query_definition({1})),
            asn1::e2ap::cause_ric_request_e::requested_info_unavailable);
  source->update({make_cell(cell_a, 1)});
  // QUERY style 2, UE Information, is not served by the DU.
  EXPECT_EQ(refusal(make_query_header(2), make_query_definition({1})),
            asn1::e2ap::cause_ric_request_e::action_not_supported);
  // A RAN parameter that the style does not serve, a UE in an E2 node query, octets that do not decode.
  EXPECT_EQ(refusal(make_query_header(1), make_query_definition({3})),
            asn1::e2ap::cause_ric_request_e::invalid_info_request);
  EXPECT_EQ(refusal(make_query_header(1, true), make_query_definition({1})),
            asn1::e2ap::cause_ric_request_e::invalid_info_request);
  EXPECT_EQ(refusal({0xff, 0xff}, make_query_definition({1})), asn1::e2ap::cause_ric_request_e::invalid_info_request);
  EXPECT_EQ(refusal(make_query_header(1), {}), asn1::e2ap::cause_ric_request_e::invalid_info_request);

  // Without the query, the function refuses every style.
  rc.set_node_info_query(false);
  EXPECT_FALSE(rc.serves_queries());
  EXPECT_EQ(refusal(make_query_header(1), make_query_definition({1})),
            asn1::e2ap::cause_ric_request_e::action_not_supported);
}
