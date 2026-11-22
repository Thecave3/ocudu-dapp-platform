// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Answers that the F1-C adapter of the DU test mode gives in place of a gNB-CU.

#include "lib/du/du_high/test_mode/f1c_du_test_mode_adapter.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include "ocudu/f1ap/f1ap_message.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;

namespace {

/// Notifier that keeps the F1AP PDUs it receives.
class recording_f1ap_notifier final : public f1ap_message_notifier
{
public:
  explicit recording_f1ap_notifier(std::vector<f1ap_message>& pdus_) : pdus(pdus_) {}
  void on_new_message(const f1ap_message& msg) override { pdus.push_back(msg); }

private:
  std::vector<f1ap_message>& pdus;
};

/// F1-C client of the gNB-CU side, which keeps the PDUs that the adapter forwards.
class recording_f1c_client final : public f1c_connection_client
{
public:
  std::unique_ptr<f1ap_message_notifier> handle_du_connection_request(std::unique_ptr<f1ap_message_notifier>) override
  {
    return std::make_unique<recording_f1ap_notifier>(forwarded);
  }

  std::vector<f1ap_message> forwarded;
};

class null_test_mode_event_notifier final : public f1c_test_mode_event_notifier
{
public:
  void on_ue_removed(rnti_t rnti) override {}
  void on_f1c_connection_drop() override {}
};

class f1c_test_mode_adapter_test : public ::testing::Test
{
protected:
  f1c_test_mode_adapter_test()
  {
    tx = adapter.handle_du_connection_request(std::make_unique<recording_f1ap_notifier>(received));
    EXPECT_NE(tx, nullptr);
  }

  recording_f1c_client                   client;
  f1c_du_test_mode_adapter               adapter{client,
                                   std::make_unique<null_test_mode_event_notifier>(),
                                   ocudulog::fetch_basic_logger("TEST")};
  std::vector<f1ap_message>              received;
  std::unique_ptr<f1ap_message_notifier> tx;
};

} // namespace

/// The DU that states the service state of a cell after a lock or an unlock gets the acknowledgement of its update, as
/// from a gNB-CU, with the transaction of the update.
TEST_F(f1c_test_mode_adapter_test, a_gnb_du_configuration_update_is_acknowledged)
{
  using namespace asn1::f1ap;
  f1ap_message upd;
  upd.pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_GNB_DU_CFG_UPD);
  gnb_du_cfg_upd_s& req          = upd.pdu.init_msg().value.gnb_du_cfg_upd();
  req->transaction_id            = 7;
  req->cells_status_list_present = true;
  req->cells_status_list.resize(1);
  req->cells_status_list[0].load_info_obj(ASN1_F1AP_ID_CELLS_STATUS_ITEM);
  req->cells_status_list[0].value().cells_status_item().service_status.service_state.value =
      service_state_opts::out_of_service;
  tx->on_new_message(upd);

  ASSERT_EQ(received.size(), 1U);
  ASSERT_EQ(received[0].pdu.type().value, f1ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(received[0].pdu.successful_outcome().value.type().value,
            f1ap_elem_procs_o::successful_outcome_c::types_opts::gnb_du_cfg_upd_ack);
  EXPECT_EQ(received[0].pdu.successful_outcome().value.gnb_du_cfg_upd_ack()->transaction_id, 7U);
}
