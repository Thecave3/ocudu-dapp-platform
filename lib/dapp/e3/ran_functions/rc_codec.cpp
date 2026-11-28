// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3sm_rc.h"

extern "C" {
#include "E3RC-Cell.h"
#include "E3RC-ControlAction.h"
#include "E3RC-ControlHeader.h"
#include "E3RC-ControlMessage.h"
#include "E3RC-ControlOutcome.h"
#include "E3RC-RRMPolicyMember.h"
#include "E3RC-RRMPolicyRatioGroup.h"
#include "E3RC-RRMPolicyRatioList.h"
#include "E3RC-RanFunctionData.h"
#include "E3RC-SNSSAI.h"
}

#include "../asn1_codec_internal.h"

using namespace ocudu;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::e3::asn1_detail;

namespace {

constexpr std::size_t maximum_groups  = 16;
constexpr std::size_t maximum_members = 16;

template <typename AsnType, typename Fill>
codec_result<std::vector<uint8_t>> encode_with(asn_TYPE_descriptor_t& descriptor, Fill&& fill) noexcept
{
  try {
    asn_owner<AsnType> value(descriptor, make_asn<AsnType>());
    fill(*value.get());
    return {encode_asn(descriptor, *value.get(), e3ap_maximum_fragment_bytes), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER encoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER encoding failure"};
  }
}

template <typename Result, typename AsnType, typename Read>
codec_result<Result>
decode_with(asn_TYPE_descriptor_t& descriptor, span<const uint8_t> bytes, const char* what, Read&& read) noexcept
{
  try {
    auto owner = decode_asn<AsnType>(descriptor, bytes, e3ap_maximum_fragment_bytes, what);
    return {read(*owner.get()), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER decoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER decoding failure"};
  }
}

uint16_t read_u16(long value, const char* what)
{
  return static_cast<uint16_t>(read_ranged(value, 0, 65535, what));
}

} // namespace

codec_result<std::vector<uint8_t>> e3rc_codec::encode(const e3rc_control_message& message) noexcept
{
  return encode_with<E3RC_ControlMessage_t>(asn_DEF_E3RC_ControlMessage, [&](E3RC_ControlMessage_t& value) {
    auto& header              = *(value.header = make_asn<E3RC_ControlHeader_t>());
    header.ricStyleType       = message.ric_style_type;
    header.ricControlActionID = message.ric_control_action_id;
    if (message.cell) {
      header.cell  = make_asn<long>();
      *header.cell = *message.cell;
    }
    if (message.rrm_policy_ratio_list.empty() || message.rrm_policy_ratio_list.size() > maximum_groups) {
      throw std::runtime_error("RRM policy ratio list exceeds its bound");
    }
    value.message.present = E3RC_ControlMessage__message_PR_sliceLevelPrbQuota;
    auto& list            = *(value.message.choice.sliceLevelPrbQuota = make_asn<E3RC_RRMPolicyRatioList_t>());
    for (const auto& group : message.rrm_policy_ratio_list) {
      auto& item = append_asn<E3RC_RRMPolicyRatioGroup_t>(list);
      if (group.members.empty() || group.members.size() > maximum_members) {
        throw std::runtime_error("RRM policy member list exceeds its bound");
      }
      for (const auto& member : group.members) {
        auto& entry = append_asn<E3RC_RRMPolicyMember_t>(item.rrmPolicyMemberList);
        set_octets(entry.plmnIdentity, member.plmn_identity.data(), member.plmn_identity.size());
        entry.sNSSAI = make_asn<E3RC_SNSSAI_t>();
        set_octets(entry.sNSSAI->sST, &member.sst, 1);
        if (member.sd) {
          const uint8_t sd[3] = {static_cast<uint8_t>(*member.sd >> 16U),
                                 static_cast<uint8_t>(*member.sd >> 8U),
                                 static_cast<uint8_t>(*member.sd)};
          entry.sNSSAI->sD    = make_asn<OCTET_STRING_t>();
          set_octets(*entry.sNSSAI->sD, sd, 3);
        }
      }
      item.minPRBPolicyRatio       = group.min_prb_policy_ratio;
      item.maxPRBPolicyRatio       = group.max_prb_policy_ratio;
      item.dedicatedPRBPolicyRatio = group.dedicated_prb_policy_ratio;
    }
  });
}

codec_result<e3rc_control_message> e3rc_codec::decode_control(span<const uint8_t> bytes) noexcept
{
  return decode_with<e3rc_control_message, E3RC_ControlMessage_t>(
      asn_DEF_E3RC_ControlMessage, bytes, "E3RC-ControlMessage", [](const E3RC_ControlMessage_t& value) {
        e3rc_control_message message;
        if (value.header == nullptr) {
          throw std::runtime_error("control header is missing");
        }
        message.ric_style_type        = read_u16(value.header->ricStyleType, "RIC style type");
        message.ric_control_action_id = read_u16(value.header->ricControlActionID, "RIC control action");
        if (value.header->cell != nullptr) {
          message.cell = read_u16(*value.header->cell, "cell");
        }
        if (value.message.present != E3RC_ControlMessage__message_PR_sliceLevelPrbQuota ||
            value.message.choice.sliceLevelPrbQuota == nullptr) {
          throw std::runtime_error("unknown control message");
        }
        const auto& list = value.message.choice.sliceLevelPrbQuota->list;
        if (list.count < 1 || static_cast<std::size_t>(list.count) > maximum_groups) {
          throw std::runtime_error("RRM policy ratio list exceeds its bound");
        }
        for (int i = 0; i != list.count; ++i) {
          const auto* item = list.array[i];
          if (item == nullptr) {
            throw std::runtime_error("RRM policy ratio group is missing");
          }
          e3rc_policy_ratio_group group;
          const auto&             members = item->rrmPolicyMemberList.list;
          if (members.count < 1 || static_cast<std::size_t>(members.count) > maximum_members) {
            throw std::runtime_error("RRM policy member list exceeds its bound");
          }
          for (int j = 0; j != members.count; ++j) {
            const auto* entry = members.array[j];
            if (entry == nullptr || entry->sNSSAI == nullptr || entry->plmnIdentity.size != 3 ||
                entry->plmnIdentity.buf == nullptr || entry->sNSSAI->sST.size != 1 ||
                entry->sNSSAI->sST.buf == nullptr ||
                (entry->sNSSAI->sD != nullptr && (entry->sNSSAI->sD->size != 3 || entry->sNSSAI->sD->buf == nullptr))) {
              throw std::runtime_error("invalid RRM policy member");
            }
            e3rc_policy_member member;
            std::memcpy(member.plmn_identity.data(), entry->plmnIdentity.buf, 3);
            member.sst = entry->sNSSAI->sST.buf[0];
            if (entry->sNSSAI->sD != nullptr) {
              const uint8_t* sd = entry->sNSSAI->sD->buf;
              member.sd         = (static_cast<uint32_t>(sd[0]) << 16U) | (static_cast<uint32_t>(sd[1]) << 8U) | sd[2];
            }
            group.members.push_back(member);
          }
          group.min_prb_policy_ratio =
              static_cast<uint8_t>(read_ranged(item->minPRBPolicyRatio, 0, 100, "minimum ratio"));
          group.max_prb_policy_ratio =
              static_cast<uint8_t>(read_ranged(item->maxPRBPolicyRatio, 0, 100, "maximum ratio"));
          group.dedicated_prb_policy_ratio =
              static_cast<uint8_t>(read_ranged(item->dedicatedPRBPolicyRatio, 0, 100, "dedicated ratio"));
          message.rrm_policy_ratio_list.push_back(std::move(group));
        }
        return message;
      });
}

codec_result<std::vector<uint8_t>> e3rc_codec::encode(const e3rc_control_outcome& outcome) noexcept
{
  return encode_with<E3RC_ControlOutcome_t>(asn_DEF_E3RC_ControlOutcome, [&](E3RC_ControlOutcome_t& value) {
    value.result =
        outcome.applied_partially ? E3RC_ControlOutcome__result_appliedPartially : E3RC_ControlOutcome__result_applied;
    set_u64(value.slotCount, outcome.slot_count);
  });
}

codec_result<e3rc_control_outcome> e3rc_codec::decode_outcome(span<const uint8_t> bytes) noexcept
{
  return decode_with<e3rc_control_outcome, E3RC_ControlOutcome_t>(
      asn_DEF_E3RC_ControlOutcome, bytes, "E3RC-ControlOutcome", [](const E3RC_ControlOutcome_t& value) {
        e3rc_control_outcome outcome;
        outcome.applied_partially = value.result == E3RC_ControlOutcome__result_appliedPartially;
        outcome.slot_count        = read_u64(value.slotCount);
        return outcome;
      });
}

codec_result<std::vector<uint8_t>> e3rc_codec::encode(const e3rc_function_data& data) noexcept
{
  return encode_with<E3RC_RanFunctionData_t>(asn_DEF_E3RC_RanFunctionData, [&](E3RC_RanFunctionData_t& value) {
    for (const auto& action : data.actions) {
      auto& item              = append_asn<E3RC_ControlAction_t>(value.actions);
      item.controlIdentifier  = action.control_identifier;
      item.ricStyleType       = action.ric_style_type;
      item.ricControlActionID = action.ric_control_action_id;
      set_octets(item.name, action.name);
      item.slotTargeted = action.slot_targeted ? 1 : 0;
    }
    for (const auto& cell : data.cells) {
      auto& item            = append_asn<E3RC_Cell_t>(value.cells);
      item.cell             = cell.cell;
      item.nofPrbs          = cell.nof_prbs;
      item.minimumLeadSlots = cell.minimum_lead_slots;
    }
    if (!data.report_definition.empty()) {
      value.reportDefinition = make_asn<OCTET_STRING_t>();
      set_octets(*value.reportDefinition, data.report_definition);
    }
  });
}

codec_result<e3rc_function_data> e3rc_codec::decode_function(span<const uint8_t> bytes) noexcept
{
  return decode_with<e3rc_function_data, E3RC_RanFunctionData_t>(
      asn_DEF_E3RC_RanFunctionData, bytes, "E3RC-RanFunctionData", [](const E3RC_RanFunctionData_t& value) {
        e3rc_function_data data;
        for (int i = 0; i != value.actions.list.count; ++i) {
          const auto&         item = *value.actions.list.array[i];
          e3rc_control_action action;
          action.control_identifier    = read_u16(item.controlIdentifier, "control identifier");
          action.ric_style_type        = read_u16(item.ricStyleType, "RIC style type");
          action.ric_control_action_id = read_u16(item.ricControlActionID, "RIC control action");
          action.name                  = read_string(item.name, 64);
          action.slot_targeted         = item.slotTargeted != 0;
          data.actions.push_back(std::move(action));
        }
        for (int i = 0; i != value.cells.list.count; ++i) {
          const auto& item = *value.cells.list.array[i];
          data.cells.push_back({read_u16(item.cell, "cell"),
                                static_cast<uint16_t>(read_ranged(item.nofPrbs, 1, 275, "PRB count")),
                                static_cast<uint16_t>(read_ranged(item.minimumLeadSlots, 1, 20480, "minimum lead"))});
        }
        if (value.reportDefinition != nullptr) {
          data.report_definition = read_bytes(*value.reportDefinition, e3ap_maximum_payload_bytes);
        }
        return data;
      });
}
