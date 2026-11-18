// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Information elements of E2SM-LLC for the REPORT services and the first CONTROL service, and their APER codec.
///
/// E2SM-LLC is the O-RAN WG3 service model "Lower Layers Control" (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05, OID
/// 1.3.6.1.4.1.53148.1.1.2.5). Its grammar is module E2SM-LLC-IEs, which
/// schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn holds unchanged. The codec is written by hand on the bit references of
/// the ASN.1 runtime. It covers the RAN function definition, the event trigger definition, the action definition, the
/// indication header and the indication message, and of the CONTROL services the control header, the control message
/// of the logical channel handling control (clause 8.3.25) and its control outcome. The DL scheduling control
/// (clause 8.3.26) and its outcome are not defined here.

#pragma once

#include "ocudu/asn1/asn1_types.h"
#include "ocudu/asn1/e2sm/e2sm_common_ies.h"
#include <array>
#include <optional>
#include <variant>
#include <vector>

namespace asn1 {
namespace e2sm_llc {

/// Most lower layers information events of an event trigger (maxnoofLLIs).
constexpr uint32_t maxnoof_llis = 63;
/// Most measurement types of an action definition (maxnoofMeasurementsToReport).
constexpr uint32_t maxnoof_meass_to_report = 65535;
/// Most measurements of an indication message (maxnoofMeasurements).
constexpr uint32_t maxnoof_meass = 63;
/// Most styles of a RAN function definition (maxnoofRICStyles).
constexpr uint32_t maxnoof_ric_styles = 63;
/// Most control actions of a control style (maxnoofControlAction).
constexpr uint32_t maxnoof_ctrl_action = 65535;
/// Most UE conditions of an event trigger (maxnoofUEInfo).
constexpr uint32_t maxnoof_ue_info = 65535;
/// Most UEs of a group of UEs (maxnoofUEs).
constexpr uint32_t maxnoof_ues = 65535;
/// Most receive antennas of an SRS copy (maxnoofReceiveAntennas).
constexpr uint32_t maxnoof_receive_antennas = 65535;
/// Most UEs of a measurement or of a CSI copy (maxnoofUEID).
constexpr uint32_t maxnoof_ue_id = 65535;
/// Most CSI reports of a UE (maxnoofCSIReports).
constexpr uint32_t maxnoof_csi_reports = 255;
/// Most bearers of a UE in a buffer status (maxnoofUEBearers).
constexpr uint32_t maxnoof_ue_bearers = 255;
/// Largest head-of-line time to live that the grammar holds in its root, in units of 0.5 ms.
constexpr uint32_t max_hol_time_to_live_root = 1032;
/// Largest head-of-line time to live, as per O-RAN.WG3.TS.E2SM-LLC, Section 8.3.21.
constexpr uint32_t max_hol_time_to_live = 1023;
/// [Implementation-defined] Largest number of bits of a BIT STRING that the codec handles, which is the largest that
/// X.691 encodes in one fragment.
constexpr uint32_t max_bit_string_bits = 16383;

// LogicalOR ::= ENUMERATED
enum class logical_or_e : uint8_t { true_value, false_value };

// LowerLayers-Info-Type ::= ENUMERATED
enum class lower_layers_info_type_e : uint8_t { srs, csi };

// LowerLayers-Meas-Type ::= ENUMERATED
enum class lower_layers_meas_type_e : uint8_t {
  dl_rlc_buffer_status,
  dl_pdcp_buffer_status,
  dl_harq_statistics,
  slot_time_stamp
};

/// \brief Unconstrained BIT STRING. The first bit of the string is the most significant bit of the first octet.
///
/// The bits after the last one in the last octet are zero.
struct bit_string_s {
  std::vector<uint8_t> octets;
  uint32_t             nof_bits = 0;

  /// Sets the string from one bit per element, first bit first.
  void from_unpacked_bits(ocudu::span<const uint8_t> bits);

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool operator==(const bit_string_s& other) const { return nof_bits == other.nof_bits and octets == other.octets; }
};

// GroupOfUEs ::= SEQUENCE
struct group_of_ues_s {
  std::optional<e2sm::cgi_c> cell_global_id;
  std::vector<e2sm::ue_id_c> ue_id_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// EventTrigger-UE-Info-Item ::= SEQUENCE
struct event_trigger_ue_info_item_s {
  /// Values: {1, ..., 65535}.
  uint32_t event_trigger_ue_id = 1;
  /// Individual UE or group of UEs.
  std::variant<e2sm::ue_id_c, group_of_ues_s> ue_type;
  std::optional<logical_or_e>                 logical_or;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// EventTrigger-UE-Info ::= SEQUENCE
struct event_trigger_ue_info_s {
  std::vector<event_trigger_ue_info_item_s> ue_info_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// SlotInfo ::= SEQUENCE
struct slot_info_s {
  /// Alternatives of the slot index, in the order of the grammar: SCS of 15, 30, 60 and 120 kHz.
  enum class scs_e : uint8_t { scs_15, scs_30, scs_60, scs_120 };

  /// Values: {0, ..., 1023}.
  uint16_t sfn = 0;
  scs_e    scs = scs_e::scs_15;
  /// Slot of the frame. Values: {0, ..., 10 * 2^scs - 1}.
  uint8_t slot_index = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const slot_info_s& other) const
  {
    return sfn == other.sfn and scs == other.scs and slot_index == other.slot_index;
  }
};

// SlotTimeStamp ::= SEQUENCE
struct slot_time_stamp_s {
  slot_info_s slot_info;
  /// Start of the slot in UTC, in the 64-bit timestamp format of RFC 5905, Section 6.
  std::array<uint8_t, 8> slot_start_time{};

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const slot_time_stamp_s& other) const
  {
    return slot_info == other.slot_info and slot_start_time == other.slot_start_time;
  }
};

// SrsSymbol-Item ::= SEQUENCE
struct srs_symbol_item_s {
  uint8_t                   srs_compression_hdr = 0;
  unbounded_octstring<true> raw_srs;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// SrsReceiveAntenna-Item ::= SEQUENCE
struct srs_receive_ant_item_s {
  /// One, two or four symbols.
  std::vector<srs_symbol_item_s> srs_symbol_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// SRS ::= SEQUENCE
struct srs_s {
  std::vector<srs_receive_ant_item_s> srs_receive_ant_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// CsiReport-Item ::= SEQUENCE
struct csi_report_item_s {
  int64_t                     csi_report_cfg_id = 0;
  bit_string_s                csi_fields_csi_report_part1;
  std::optional<bit_string_s> csi_fields_csi_report_part2;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// CsiUeIdentifier-Item ::= SEQUENCE
struct csi_ue_id_item_s {
  enum class ch_carrying_uci_e : uint8_t { pucch, pusch };

  e2sm::ue_id_c                  ue_id;
  ch_carrying_uci_e              ch_carrying_uci = ch_carrying_uci_e::pucch;
  std::vector<csi_report_item_s> csi_report_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// CSI ::= SEQUENCE
struct csi_s {
  std::vector<csi_ue_id_item_s> csi_ue_id_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlRlcUeBearers-Item ::= SEQUENCE
struct dl_rlc_ue_bearers_item_s {
  /// Values: {1, ..., 32}.
  uint8_t lc_id                  = 1;
  int64_t dl_rlc_buffer_occupancy = 0;
  /// In units of 0.5 ms. Values: {0, ..., 1032}.
  uint16_t dl_rlc_hol_time_to_live = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlRlcUeIdentifiers-Item ::= SEQUENCE
struct dl_rlc_ue_ids_item_s {
  e2sm::ue_id_c                         ue_id;
  std::vector<dl_rlc_ue_bearers_item_s> dl_rlc_ue_bearers_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlRlcBufferStatus ::= SEQUENCE
struct dl_rlc_buffer_status_s {
  std::vector<dl_rlc_ue_ids_item_s> dl_rlc_ue_ids_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlPdcpUeBearers-Item ::= SEQUENCE
struct dl_pdcp_ue_bearers_item_s {
  /// Values: {1, ..., 32}.
  uint8_t drb_id                   = 1;
  int64_t dl_pdcp_buffer_occupancy = 0;
  /// In units of 0.5 ms. Values: {0, ..., 1032}.
  uint16_t dl_pdcp_hol_time_to_live = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlPdcpUeIdentifiers-Item ::= SEQUENCE
struct dl_pdcp_ue_ids_item_s {
  e2sm::ue_id_c                          ue_id;
  std::vector<dl_pdcp_ue_bearers_item_s> dl_pdcp_ue_bearers_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlPdcpBufferStatus ::= SEQUENCE
struct dl_pdcp_buffer_status_s {
  std::vector<dl_pdcp_ue_ids_item_s> dl_pdcp_ue_ids_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlHarqCodeword-Item ::= SEQUENCE
struct dl_harq_codeword_item_s {
  int64_t dl_su_ack_count  = 0;
  int64_t dl_su_nack_count = 0;
  int64_t dl_su_dtx_count  = 0;
  int64_t dl_mu_ack_count  = 0;
  int64_t dl_mu_nack_count = 0;
  int64_t dl_mu_dtx_count  = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlHarqUeIdentifier-Item ::= SEQUENCE
struct dl_harq_ue_id_item_s {
  e2sm::ue_id_c harq_ue_id;
  /// One or two codewords.
  std::vector<dl_harq_codeword_item_s> dl_harq_codeword_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// DlHarqStatistics ::= SEQUENCE
struct dl_harq_statistics_s {
  std::vector<dl_harq_ue_id_item_s> dl_harq_ue_id_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-EventTrigger-Format1-Item ::= SEQUENCE
struct e2sm_llc_event_trigger_format1_item_s {
  /// Values: {1, ..., 65535}.
  uint32_t                               ric_event_trigger_condition_id = 1;
  lower_layers_info_type_e               lower_layers_info_type         = lower_layers_info_type_e::srs;
  std::optional<event_trigger_ue_info_s> associated_ue_info;
  std::optional<logical_or_e>            logical_or;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-EventTrigger-Format1 ::= SEQUENCE
struct e2sm_llc_event_trigger_format1_s {
  std::vector<e2sm_llc_event_trigger_format1_item_s> msg_list;
  std::optional<event_trigger_ue_info_s>             global_associated_ue_info;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-EventTrigger-Format2 ::= SEQUENCE
struct e2sm_llc_event_trigger_format2_s {
  /// In milliseconds. Values: {1, ..., 65535}.
  uint32_t                               report_period = 1;
  std::optional<event_trigger_ue_info_s> associated_ue_info;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-EventTrigger ::= SEQUENCE
struct e2sm_llc_event_trigger_s {
  std::variant<e2sm_llc_event_trigger_format1_s, e2sm_llc_event_trigger_format2_s> ric_event_trigger_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ActionDefinition-Format1 ::= SEQUENCE
struct e2sm_llc_action_definition_format1_s {
  lower_layers_info_type_e lower_layers_info_type = lower_layers_info_type_e::srs;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ActionDefinition-Format2 ::= SEQUENCE
struct e2sm_llc_action_definition_format2_s {
  std::vector<lower_layers_meas_type_e> meas_to_report_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ActionDefinition ::= SEQUENCE
struct e2sm_llc_action_definition_s {
  int64_t ric_style_type = 0;
  std::variant<e2sm_llc_action_definition_format1_s, e2sm_llc_action_definition_format2_s>
      ric_action_definition_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-IndicationHeader ::= SEQUENCE
struct e2sm_llc_ind_hdr_s {
  /// Condition of the event trigger that caused the indication, of indication header format 1.
  std::optional<uint32_t> ric_event_trigger_condition_id;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-IndicationMessage-Format1 ::= SEQUENCE
struct e2sm_llc_ind_msg_format1_s {
  slot_time_stamp_s           slot_time_stamp;
  std::variant<srs_s, csi_s> lower_layers_info_type;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

/// Alternative slotTimeStamp of a lower layers measurement, which is NULL.
struct slot_time_stamp_meas_s {};

// LowerLayersMeasurement-Item ::= SEQUENCE
struct lower_layers_meas_item_s {
  slot_time_stamp_s slot_time_stamp;
  std::variant<dl_rlc_buffer_status_s, dl_pdcp_buffer_status_s, dl_harq_statistics_s, slot_time_stamp_meas_s>
      lower_layers_meas_type;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-IndicationMessage-Format2 ::= SEQUENCE
struct e2sm_llc_ind_msg_format2_s {
  std::vector<lower_layers_meas_item_s> lower_layers_meas_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-IndicationMessage ::= SEQUENCE
struct e2sm_llc_ind_msg_s {
  std::variant<e2sm_llc_ind_msg_format1_s, e2sm_llc_ind_msg_format2_s> ric_ind_msg_formats;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

/// Most logical channels of a UE in one list of a logical channel handling control (maxnoofLogicalChannels).
constexpr uint32_t maxnoof_lcs = 63;

// LogicalChanContByNearRTRicToAdd-Item ::= SEQUENCE and LogicalChanContByNearRTRicToRel-Item ::= SEQUENCE, which have
// the same elements.
struct lc_cont_by_near_rt_ric_item_s {
  /// Values: {1, ..., 32}.
  uint8_t lc_id = 1;
  /// Slot from which the Near-RT RIC controls the logical channel, or from which the node does again.
  slot_info_s start_slot_num;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
  bool          operator==(const lc_cont_by_near_rt_ric_item_s& other) const
  {
    return lc_id == other.lc_id and start_slot_num == other.start_slot_num;
  }
};

// LogicalChannelUEID-Item ::= SEQUENCE
struct lc_ue_id_item_s {
  e2sm::ue_id_c ue_id;
  /// Logical channels that the Near-RT RIC takes. The grammar asks for one item at least.
  std::vector<lc_cont_by_near_rt_ric_item_s> lc_cont_by_near_rt_ric_to_add_list;
  /// Logical channels that the Near-RT RIC hands back. The grammar asks for one item at least.
  std::vector<lc_cont_by_near_rt_ric_item_s> lc_cont_by_near_rt_ric_to_rel_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// LogicalChannelHandlingControl ::= SEQUENCE
struct lc_handling_ctrl_s {
  std::vector<lc_ue_id_item_s> lc_ue_id_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ControlHeader ::= SEQUENCE
struct e2sm_llc_ctrl_hdr_s {
  /// Elements of control header format 1, the one alternative.
  int64_t ric_style_type = 0;
  /// Values: {1, ..., 65535}.
  uint32_t ric_ctrl_action_id = 1;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ControlMessage ::= SEQUENCE
struct e2sm_llc_ctrl_msg_s {
  /// Alternatives of controlType of control message format 1, in the order of the grammar.
  enum class ctrl_type_e : uint8_t { lc_handling_ctrl, dl_sched_ctrl };

  ctrl_type_e ctrl_type = ctrl_type_e::lc_handling_ctrl;
  /// Content of the alternative logicalChannelHandlingControl.
  lc_handling_ctrl_s lc_handling_ctrl;

  /// Packs a logical channel handling control. The alternative dlSchedulingControl is refused.
  OCUDUASN_CODE pack(bit_ref& bref) const;
  /// \brief Unpacks a control message.
  ///
  /// The content of the alternative dlSchedulingControl is not coded: the decoding stops at the alternative, with
  /// \c ctrl_type set, so that the receiver can name what it does not support.
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-ControlOutcome ::= SEQUENCE
struct e2sm_llc_ctrl_outcome_s {
  /// ReceivedTimestamp of the alternative logicalChannelHandling of control outcome format 1: the time at which the
  /// node received the control, in UTC, in the 64-bit timestamp format of RFC 5905, Section 6.
  std::array<uint8_t, 8> received_timestamp{};

  OCUDUASN_CODE pack(bit_ref& bref) const;
  /// Unpacks a control outcome. The alternative dlSchedulingParameters is refused.
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// RANFunctionDefinition-EventTrigger-Style-Item ::= SEQUENCE
struct ran_function_definition_event_trigger_style_item_s {
  int64_t                              ric_event_trigger_style_type = 0;
  printable_string<1, 150, true, true> ric_event_trigger_style_name;
  int64_t                              ric_event_trigger_format_type = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// RANFunctionDefinition-Report-Item ::= SEQUENCE
struct ran_function_definition_report_item_s {
  int64_t                              ric_report_style_type = 0;
  printable_string<1, 150, true, true> ric_report_style_name;
  int64_t                              ric_supported_event_trigger_style_type = 0;
  int64_t                              ric_report_action_format_type          = 0;
  int64_t                              ric_ind_hdr_format_type                = 0;
  int64_t                              ric_ind_msg_format_type                = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// RANFunctionDefinition-Control-Action-Item ::= SEQUENCE
struct ran_function_definition_ctrl_action_item_s {
  /// Values: {1, ..., 65535}.
  uint32_t                             ric_ctrl_action_id = 1;
  printable_string<1, 150, true, true> ric_ctrl_action_name;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// RANFunctionDefinition-Control-Item ::= SEQUENCE
struct ran_function_definition_ctrl_item_s {
  int64_t                                                 ric_ctrl_style_type = 0;
  printable_string<1, 150, true, true>                    ric_ctrl_style_name;
  std::vector<ran_function_definition_ctrl_action_item_s> ric_ctrl_action_list;
  int64_t                                                 ric_ctrl_hdr_format_type = 0;
  int64_t                                                 ric_ctrl_msg_format_type = 0;
  std::optional<int64_t>                                  ric_call_process_id_format_type;
  int64_t                                                 ric_ctrl_outcome_format_type = 0;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E2SM-LLC-RANFunctionDefinition ::= SEQUENCE
struct e2sm_llc_ran_function_definition_s {
  e2sm::ra_nfunction_name_s ran_function_name;
  /// Styles of RANFunctionDefinition-EventTrigger. Empty when the function definition does not hold the element.
  std::vector<ran_function_definition_event_trigger_style_item_s> ric_event_trigger_style_list;
  /// Styles of RANFunctionDefinition-Report. Empty when the function definition does not hold the element.
  std::vector<ran_function_definition_report_item_s> ric_report_style_list;
  /// Styles of RANFunctionDefinition-Control. Empty when the function definition does not hold the element.
  std::vector<ran_function_definition_ctrl_item_s> ric_ctrl_style_list;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

} // namespace e2sm_llc
} // namespace asn1
