// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Information elements of E2SM-DAPP and their APER codec.
///
/// E2SM-DAPP is the E2 service model of Northeastern University (RAN function 255, OID 1.3.6.1.4.1.53148.1.1.255.3)
/// that carries dApp traffic between an E2 node and an xApp. Its grammar is module E2SM-DAPP-IEs, which
/// schemas/e2/e2sm_dapp-1.0.0.asn holds unchanged. The codec is written by hand on the bit references of the ASN.1
/// runtime. The type and field names are the ones the fixtures of the reference test vectors are written against.

#pragma once

#include "ocudu/asn1/asn1_types.h"
#include <variant>
#include <vector>

namespace asn1 {
namespace e2sm_dapp {

/// Largest indication message data, in octets (maxE2SMDAPPIndMsgSize).
constexpr int64_t max_e2sm_dapp_ind_msg_size = 32768;
/// Largest control message data, in octets (maxE2SMDAPPCtrlMsgSize).
constexpr int64_t max_e2sm_dapp_ctrl_msg_size = 32768;
/// Most dApps in a dApp E3 subscription list (maxnoofDApps).
constexpr int64_t maxnoof_dapps = 256;
/// Most E3 RAN functions of one dApp (maxnoofSubscribedE3RANFunctions).
constexpr int64_t maxnoof_subscribed_e3_ran_functions = 64;
/// Most report styles in a RAN function definition (maxnoofDAPPReportStyles).
constexpr int64_t maxnoof_dapp_report_styles = 2;
/// Most control styles in a RAN function definition (maxnoofDAPPControlStyles).
constexpr int64_t maxnoof_dapp_control_styles = 1;
/// Largest value of the identifiers that are INTEGER (0..4294967295, ...).
constexpr uint64_t max_e2sm_dapp_id = 4294967295U;

/// \brief OCTET STRING (SIZE(1..32768)) that holds its octets on the heap.
///
/// The bounded octet string of the runtime keeps its upper bound of octets inside the object, which is 32 KiB in every
/// indication and control message here.
class payload_octstring : public std::vector<uint8_t>
{
public:
  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// RANfunction-Name ::= SEQUENCE
struct ran_function_name_s {
  bool                                  ext                           = false;
  bool                                  ran_function_instance_present = false;
  printable_string<1, 150, true, true>  ran_function_short_name;
  printable_string<1, 1000, true, true> ran_function_e2sm_o_id;
  printable_string<1, 150, true, true>  ran_function_description;
  int64_t                               ran_function_instance = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_name_s& other) const;
  bool          operator!=(const ran_function_name_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-EventTrigger-Format1 ::= SEQUENCE
struct e2sm_dapp_event_trigger_format1_s {
  OCUDUASN_CODE pack(bit_ref& bref) const { return OCUDUASN_SUCCESS; }
  OCUDUASN_CODE unpack(cbit_ref& bref) { return OCUDUASN_SUCCESS; }
  bool          operator==(const e2sm_dapp_event_trigger_format1_s&) const { return true; }
};

// E2SM-DAPP-EventTrigger ::= SEQUENCE
struct e2sm_dapp_event_trigger_s {
  struct ric_event_trigger_formats_c_ {
    struct types_opts {
      enum options { event_trigger_format1, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const { return "eventTrigger-Format1"; }
      uint8_t     to_number() const { return 1; }
    };
    using types = enumerated<types_opts, true>;

    types                                    type() const { return types::event_trigger_format1; }
    e2sm_dapp_event_trigger_format1_s&       event_trigger_format1() { return c; }
    const e2sm_dapp_event_trigger_format1_s& event_trigger_format1() const { return c; }
    bool operator==(const ric_event_trigger_formats_c_& other) const { return c == other.c; }

  private:
    e2sm_dapp_event_trigger_format1_s c;
  };

  bool                         ext = false;
  ric_event_trigger_formats_c_ ric_event_trigger_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_event_trigger_s& other) const
  {
    return ric_event_trigger_formats == other.ric_event_trigger_formats;
  }
  bool operator!=(const e2sm_dapp_event_trigger_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ActionDefinition-Format1 ::= SEQUENCE
struct e2sm_dapp_action_definition_format1_s {
  OCUDUASN_CODE pack(bit_ref& bref) const { return OCUDUASN_SUCCESS; }
  OCUDUASN_CODE unpack(cbit_ref& bref) { return OCUDUASN_SUCCESS; }
  bool          operator==(const e2sm_dapp_action_definition_format1_s&) const { return true; }
};

// E2SM-DAPP-ActionDefinition ::= SEQUENCE
struct e2sm_dapp_action_definition_s {
  struct action_definition_formats_c_ {
    struct types_opts {
      enum options { action_definition_format1, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const { return "actionDefinition-Format1"; }
      uint8_t     to_number() const { return 1; }
    };
    using types = enumerated<types_opts, true>;

    types                                        type() const { return types::action_definition_format1; }
    e2sm_dapp_action_definition_format1_s&       action_definition_format1() { return c; }
    const e2sm_dapp_action_definition_format1_s& action_definition_format1() const { return c; }
    bool operator==(const action_definition_formats_c_& other) const { return c == other.c; }

  private:
    e2sm_dapp_action_definition_format1_s c;
  };

  bool                         ext            = false;
  int64_t                      ric_style_type = 0;
  action_definition_formats_c_ action_definition_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_action_definition_s& other) const
  {
    return ric_style_type == other.ric_style_type and action_definition_formats == other.action_definition_formats;
  }
  bool operator!=(const e2sm_dapp_action_definition_s& other) const { return not(*this == other); }
};

// DAppE3Subscription-Item ::= SEQUENCE
struct dapp_e3_subscription_item_s {
  using subscribed_e3_ran_functions_l_ = bounded_array<uint64_t, 64>;

  bool                           ext     = false;
  uint64_t                       dapp_id = 0;
  subscribed_e3_ran_functions_l_ subscribed_e3_ran_functions;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const dapp_e3_subscription_item_s& other) const
  {
    return dapp_id == other.dapp_id and subscribed_e3_ran_functions == other.subscribed_e3_ran_functions;
  }
  bool operator!=(const dapp_e3_subscription_item_s& other) const { return not(*this == other); }
};

// DAppE3Subscription-List ::= SEQUENCE (SIZE (0..256)) OF DAppE3Subscription-Item
using dapp_e3_subscription_list_l = dyn_array<dapp_e3_subscription_item_s>;

// RANFunctionDefinition-Report-Item ::= SEQUENCE
struct ran_function_definition_report_item_s {
  bool                                 ext                           = false;
  bool                                 dapp_e3_subscriptions_present = false;
  int64_t                              ric_report_style_type         = 0;
  printable_string<1, 150, true, true> ric_report_style_name;
  int64_t                              ric_ind_hdr_format_type = 0;
  int64_t                              ric_ind_msg_format_type = 0;
  dapp_e3_subscription_list_l          dapp_e3_subscriptions;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_definition_report_item_s& other) const;
  bool          operator!=(const ran_function_definition_report_item_s& other) const { return not(*this == other); }
};

// RANFunctionDefinition-Control-Item ::= SEQUENCE
struct ran_function_definition_ctrl_item_s {
  bool                                 ext                           = false;
  bool                                 dapp_e3_subscriptions_present = false;
  int64_t                              ric_ctrl_style_type           = 0;
  printable_string<1, 150, true, true> ric_ctrl_style_name;
  int64_t                              ric_ctrl_hdr_format_type     = 0;
  int64_t                              ric_ctrl_msg_format_type     = 0;
  int64_t                              ric_ctrl_outcome_format_type = 0;
  dapp_e3_subscription_list_l          dapp_e3_subscriptions;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_definition_ctrl_item_s& other) const;
  bool          operator!=(const ran_function_definition_ctrl_item_s& other) const { return not(*this == other); }
};

// RANFunctionDefinition-EventTrigger ::= SEQUENCE
struct ran_function_definition_event_trigger_s {
  bool ext = false;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_definition_event_trigger_s&) const { return true; }
};

// RANFunctionDefinition-Report ::= SEQUENCE
struct ran_function_definition_report_s {
  using ric_report_style_list_l_ = dyn_array<ran_function_definition_report_item_s>;

  bool                     ext = false;
  ric_report_style_list_l_ ric_report_style_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_definition_report_s& other) const
  {
    return ric_report_style_list == other.ric_report_style_list;
  }
};

// RANFunctionDefinition-Control ::= SEQUENCE
struct ran_function_definition_ctrl_s {
  using ric_ctrl_style_list_l_ = dyn_array<ran_function_definition_ctrl_item_s>;

  bool                   ext = false;
  ric_ctrl_style_list_l_ ric_ctrl_style_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const ran_function_definition_ctrl_s& other) const
  {
    return ric_ctrl_style_list == other.ric_ctrl_style_list;
  }
};

// E2SM-DAPP-RANFunctionDefinition ::= SEQUENCE
struct e2sm_dapp_ran_function_definition_s {
  bool                                    ext                                           = false;
  bool                                    ran_function_definition_event_trigger_present = false;
  bool                                    ran_function_definition_report_present        = false;
  bool                                    ran_function_definition_ctrl_present          = false;
  ran_function_name_s                     ran_function_name;
  ran_function_definition_event_trigger_s ran_function_definition_event_trigger;
  ran_function_definition_report_s        ran_function_definition_report;
  ran_function_definition_ctrl_s          ran_function_definition_ctrl;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ran_function_definition_s& other) const;
  bool          operator!=(const e2sm_dapp_ran_function_definition_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-IndicationHeader-Format1 ::= SEQUENCE
struct e2sm_dapp_ind_hdr_format1_s {
  bool                     ext                   = false;
  bool                     node_cu_du_id_present = false;
  bool                     timestamp_present     = false;
  bool                     sequence_id_present   = false;
  uint64_t                 ran_function_id       = 0;
  uint64_t                 dapp_id               = 0;
  uint8_t                  node_type             = 0;
  fixed_octstring<3, true> node_plmn_id{std::array<uint8_t, 3>{}};
  uint64_t                 node_nb_id    = 0;
  uint64_t                 node_cu_du_id = 0;
  int64_t                  timestamp     = 0;
  int64_t                  sequence_id   = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ind_hdr_format1_s& other) const;
  bool          operator!=(const e2sm_dapp_ind_hdr_format1_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-IndicationHeader-Format2 ::= SEQUENCE
struct e2sm_dapp_ind_hdr_format2_s {
  bool                     ext                   = false;
  bool                     node_cu_du_id_present = false;
  bool                     timestamp_present     = false;
  bool                     sequence_id_present   = false;
  uint8_t                  node_type             = 0;
  fixed_octstring<3, true> node_plmn_id{std::array<uint8_t, 3>{}};
  uint64_t                 node_nb_id    = 0;
  uint64_t                 node_cu_du_id = 0;
  int64_t                  timestamp     = 0;
  int64_t                  sequence_id   = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ind_hdr_format2_s& other) const;
  bool          operator!=(const e2sm_dapp_ind_hdr_format2_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-IndicationHeader ::= SEQUENCE
struct e2sm_dapp_ind_hdr_s {
  struct ric_ind_hdr_formats_c_ {
    struct types_opts {
      enum options { ind_hdr_format1, ind_hdr_format2, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const;
      uint8_t     to_number() const { return static_cast<uint8_t>(value + 1); }
    };
    using types = enumerated<types_opts, true>;

    void                               set(types::options e = types::nulltype);
    types                              type() const { return type_; }
    e2sm_dapp_ind_hdr_format1_s&       ind_hdr_format1() { return std::get<e2sm_dapp_ind_hdr_format1_s>(c); }
    e2sm_dapp_ind_hdr_format2_s&       ind_hdr_format2() { return std::get<e2sm_dapp_ind_hdr_format2_s>(c); }
    const e2sm_dapp_ind_hdr_format1_s& ind_hdr_format1() const { return std::get<e2sm_dapp_ind_hdr_format1_s>(c); }
    const e2sm_dapp_ind_hdr_format2_s& ind_hdr_format2() const { return std::get<e2sm_dapp_ind_hdr_format2_s>(c); }
    e2sm_dapp_ind_hdr_format1_s&       set_ind_hdr_format1();
    e2sm_dapp_ind_hdr_format2_s&       set_ind_hdr_format2();
    bool                               operator==(const ric_ind_hdr_formats_c_& other) const
    {
      return type_.value == other.type_.value and c == other.c;
    }

  private:
    types                                                                                  type_;
    std::variant<std::monostate, e2sm_dapp_ind_hdr_format1_s, e2sm_dapp_ind_hdr_format2_s> c;
  };

  bool                   ext = false;
  ric_ind_hdr_formats_c_ ric_ind_hdr_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool operator==(const e2sm_dapp_ind_hdr_s& other) const { return ric_ind_hdr_formats == other.ric_ind_hdr_formats; }
  bool operator!=(const e2sm_dapp_ind_hdr_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-IndicationMessage-Format1 ::= SEQUENCE
struct e2sm_dapp_ind_msg_format1_s {
  bool              ext       = false;
  uint16_t          data_size = 0;
  payload_octstring data;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ind_msg_format1_s& other) const
  {
    return data_size == other.data_size and data == other.data;
  }
};

// E2SM-DAPP-IndicationMessage-Format2 ::= SEQUENCE
struct e2sm_dapp_ind_msg_format2_s {
  bool                        ext = false;
  dapp_e3_subscription_list_l dapp_e3_subscriptions;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ind_msg_format2_s& other) const
  {
    return dapp_e3_subscriptions == other.dapp_e3_subscriptions;
  }
};

// E2SM-DAPP-IndicationMessage ::= SEQUENCE
struct e2sm_dapp_ind_msg_s {
  struct ric_ind_msg_formats_c_ {
    struct types_opts {
      enum options { ind_msg_format1, ind_msg_format2, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const;
      uint8_t     to_number() const { return static_cast<uint8_t>(value + 1); }
    };
    using types = enumerated<types_opts, true>;

    void                               set(types::options e = types::nulltype);
    types                              type() const { return type_; }
    e2sm_dapp_ind_msg_format1_s&       ind_msg_format1() { return std::get<e2sm_dapp_ind_msg_format1_s>(c); }
    e2sm_dapp_ind_msg_format2_s&       ind_msg_format2() { return std::get<e2sm_dapp_ind_msg_format2_s>(c); }
    const e2sm_dapp_ind_msg_format1_s& ind_msg_format1() const { return std::get<e2sm_dapp_ind_msg_format1_s>(c); }
    const e2sm_dapp_ind_msg_format2_s& ind_msg_format2() const { return std::get<e2sm_dapp_ind_msg_format2_s>(c); }
    e2sm_dapp_ind_msg_format1_s&       set_ind_msg_format1();
    e2sm_dapp_ind_msg_format2_s&       set_ind_msg_format2();
    bool                               operator==(const ric_ind_msg_formats_c_& other) const
    {
      return type_.value == other.type_.value and c == other.c;
    }

  private:
    types                                                                                  type_;
    std::variant<std::monostate, e2sm_dapp_ind_msg_format1_s, e2sm_dapp_ind_msg_format2_s> c;
  };

  bool                   ext = false;
  ric_ind_msg_formats_c_ ric_ind_msg_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool operator==(const e2sm_dapp_ind_msg_s& other) const { return ric_ind_msg_formats == other.ric_ind_msg_formats; }
  bool operator!=(const e2sm_dapp_ind_msg_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ControlHeader-Format1 ::= SEQUENCE
struct e2sm_dapp_ctrl_hdr_format1_s {
  bool     ext                 = false;
  bool     timestamp_present   = false;
  bool     sequence_id_present = false;
  uint64_t ran_function_id     = 0;
  uint64_t dapp_id             = 0;
  int64_t  timestamp           = 0;
  int64_t  sequence_id         = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_hdr_format1_s& other) const;
  bool          operator!=(const e2sm_dapp_ctrl_hdr_format1_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ControlHeader ::= SEQUENCE
struct e2sm_dapp_ctrl_hdr_s {
  struct ric_ctrl_hdr_formats_c_ {
    struct types_opts {
      enum options { ctrl_hdr_format1, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const { return "controlHeader-Format1"; }
      uint8_t     to_number() const { return 1; }
    };
    using types = enumerated<types_opts, true>;

    types                               type() const { return types::ctrl_hdr_format1; }
    e2sm_dapp_ctrl_hdr_format1_s&       ctrl_hdr_format1() { return c; }
    const e2sm_dapp_ctrl_hdr_format1_s& ctrl_hdr_format1() const { return c; }
    bool                                operator==(const ric_ctrl_hdr_formats_c_& other) const { return c == other.c; }

  private:
    e2sm_dapp_ctrl_hdr_format1_s c;
  };

  bool                    ext = false;
  ric_ctrl_hdr_formats_c_ ric_ctrl_hdr_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_hdr_s& other) const
  {
    return ric_ctrl_hdr_formats == other.ric_ctrl_hdr_formats;
  }
  bool operator!=(const e2sm_dapp_ctrl_hdr_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ControlMessage-Format1 ::= SEQUENCE
struct e2sm_dapp_ctrl_msg_format1_s {
  bool              ext       = false;
  uint16_t          data_size = 0;
  payload_octstring data;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_msg_format1_s& other) const
  {
    return data_size == other.data_size and data == other.data;
  }
};

// E2SM-DAPP-ControlMessage ::= SEQUENCE
struct e2sm_dapp_ctrl_msg_s {
  struct ric_ctrl_msg_formats_c_ {
    struct types_opts {
      enum options { ctrl_msg_format1, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const { return "controlMessage-Format1"; }
      uint8_t     to_number() const { return 1; }
    };
    using types = enumerated<types_opts, true>;

    types                               type() const { return types::ctrl_msg_format1; }
    e2sm_dapp_ctrl_msg_format1_s&       ctrl_msg_format1() { return c; }
    const e2sm_dapp_ctrl_msg_format1_s& ctrl_msg_format1() const { return c; }
    bool                                operator==(const ric_ctrl_msg_formats_c_& other) const { return c == other.c; }

  private:
    e2sm_dapp_ctrl_msg_format1_s c;
  };

  bool                    ext = false;
  ric_ctrl_msg_formats_c_ ric_ctrl_msg_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_msg_s& other) const
  {
    return ric_ctrl_msg_formats == other.ric_ctrl_msg_formats;
  }
  bool operator!=(const e2sm_dapp_ctrl_msg_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ControlOutcome-Format1 ::= SEQUENCE
struct e2sm_dapp_ctrl_outcome_format1_s {
  bool                      ext                     = false;
  bool                      timestamp_present       = false;
  bool                      sequence_id_present     = false;
  bool                      e3_ctrl_outcome_present = false;
  int64_t                   timestamp               = 0;
  int64_t                   sequence_id             = 0;
  unbounded_octstring<true> e3_ctrl_outcome;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_outcome_format1_s& other) const;
  bool          operator!=(const e2sm_dapp_ctrl_outcome_format1_s& other) const { return not(*this == other); }
};

// E2SM-DAPP-ControlOutcome ::= SEQUENCE
struct e2sm_dapp_ctrl_outcome_s {
  struct ric_ctrl_outcome_formats_c_ {
    struct types_opts {
      enum options { ctrl_outcome_format1, /*...*/ nulltype } value;
      using number_type = uint8_t;

      const char* to_string() const { return "controlOutcome-Format1"; }
      uint8_t     to_number() const { return 1; }
    };
    using types = enumerated<types_opts, true>;

    types                                   type() const { return types::ctrl_outcome_format1; }
    e2sm_dapp_ctrl_outcome_format1_s&       ctrl_outcome_format1() { return c; }
    const e2sm_dapp_ctrl_outcome_format1_s& ctrl_outcome_format1() const { return c; }
    bool operator==(const ric_ctrl_outcome_formats_c_& other) const { return c == other.c; }

  private:
    e2sm_dapp_ctrl_outcome_format1_s c;
  };

  bool                        ext = false;
  ric_ctrl_outcome_formats_c_ ric_ctrl_outcome_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const e2sm_dapp_ctrl_outcome_s& other) const
  {
    return ric_ctrl_outcome_formats == other.ric_ctrl_outcome_formats;
  }
  bool operator!=(const e2sm_dapp_ctrl_outcome_s& other) const { return not(*this == other); }
};

} // namespace e2sm_dapp
} // namespace asn1
