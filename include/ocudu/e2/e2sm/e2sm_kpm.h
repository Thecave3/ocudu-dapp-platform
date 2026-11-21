// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include <string>
#include <vector>

namespace ocudu {

/* Metric Levels */
enum e2sm_kpm_metric_level_enum {
  E2_NODE_LEVEL  = 0x01,
  UE_LEVEL       = 0x02,
  QOS_FLOW_LEVEL = 0x04,
  ALL_LEVELS     = 0x07,
  UNKNOWN_LEVEL  = 0x10
};

/* Metric Labels */
enum e2sm_kpm_label_enum {
  NO_LABEL                  = 0x00000001, // if included, other labels shall not be included (and vice versa)
  PLMN_ID_LABEL             = 0x00000002,
  SLICE_ID_LABEL            = 0x00000004,
  FIVE_QI_LABEL             = 0x00000008,
  QFI_LABEL                 = 0x00000010,
  QCI_LABEL                 = 0x00000020,
  QCI_MAX_LABEL             = 0x00000040,
  QCI_MIN_LABEL             = 0x00000080,
  ARP_MAX_LABEL             = 0x00000100,
  ARP_MIN_LABEL             = 0x00000200,
  BITRATE_RANGE_LABEL       = 0x00000400,
  LAYER_MU_MIMO_LABEL       = 0x00000800,
  SUM_LABEL                 = 0x00001000,
  DIST_BIN_X_LABEL          = 0x00002000,
  DIST_BIN_Y_LABEL          = 0x00004000,
  DIST_BIN_Z_LABEL          = 0x00008000,
  PRE_LABEL_OVERRIDE_LABEL  = 0x00010000,
  START_END_IND_LABEL       = 0x00020000,
  MIN_LABEL                 = 0x00040000,
  MAX_LABEL                 = 0x00080000,
  AVG_LABEL                 = 0x00100000,
  SSB_IDX_LABEL             = 0x00200000,
  NON_GO_B_BFMODE_IDX_LABEL = 0x00400000,
  MIMO_MODE_IDX_LABEL       = 0x00800000,
  ALL_VALUE_TYPE_LABELS     = 0x001c1000, // SUM | MIN | MAX | AVG
  ALL_SUBCOUNTER_LABELS     = 0x00e3effe,
  ALL_LABELS                = 0x00ffffff,
  UNKNOWN_LABEL             = 0x10000000
};

class e2sm_kpm_meas_provider
{
public:
  virtual ~e2sm_kpm_meas_provider() = default;

  /// \brief get names of the supported metrics
  /// \param[in] level the level of the requested metrics (E2_Node or UE)
  /// \return Returns vector with metrics names
  virtual std::vector<std::string> get_supported_metric_names(e2sm_kpm_metric_level_enum level) = 0;

  /// \brief check if cell with cell global id is supported
  /// \param[in] cell_global_id of the required cell
  /// \return Returns True if cell is present
  virtual bool is_cell_supported(const asn1::e2sm::cgi_c& cell_global_id) = 0;

  /// \brief check if UE with ueid is supported
  /// \param[in] ueid of the required UE
  /// \return Returns True if UE is present
  virtual bool is_ue_supported(const asn1::e2sm::ue_id_c& ueid) = 0;

  /// \brief check if a test condition is evaluated when the matching UEs are collected
  /// \param[in] test_cond_info defines the type, the expression and the value of the test condition
  /// \return Returns True if the test condition is evaluated
  virtual bool is_test_cond_supported(const asn1::e2sm::test_cond_info_s& test_cond_info) = 0;

  /// \brief check if a metric with labels, level and optional cell scope is supported
  /// \param[in] meas_type defines the metric
  /// \param[in] label if metric can be measured with the given label
  /// \param[in] level if metric can be measured at the given level
  /// \param[in] cell_scope if metric can be measured for a single cell
  /// \return Returns True if metric is supported with given labels, level and cell_scope
  virtual bool is_metric_supported(const asn1::e2sm::meas_type_c&   meas_type,
                                   const asn1::e2sm::meas_label_s&  label,
                                   const e2sm_kpm_metric_level_enum level,
                                   const bool&                      cell_scope) = 0;

  /// \brief collected UE ids of the UEs matching the requested conditions
  /// \param[in] matching_cond_list defines the conditions to be satisfied
  /// \param[out] ues contains UE ids of the UEs matching the required conditions
  /// \return Returns True if there is at least one UE matching the required conditions
  virtual bool get_ues_matching_test_conditions(const asn1::e2sm::matching_cond_list_l& matching_cond_list,
                                                std::vector<asn1::e2sm::ue_id_c>&       ues) = 0;

  /// \brief collected UE ids of the UEs matching the requested conditions
  /// \param[in] matching_ue_cond_list defines the conditions to be satisfied
  /// \param[out] ues contains UE ids of the UEs matching the required conditions
  /// \return Returns True if there is at least one UE matching the required conditions
  virtual bool
  get_ues_matching_test_conditions(const asn1::e2sm::matching_ue_cond_per_sub_list_l& matching_ue_cond_list,
                                   std::vector<asn1::e2sm::ue_id_c>&                  ues) = 0;

  /// \brief collected measurements for the given metric
  /// \param[in] meas_type defines the metric to measure
  /// \param[in] label_info_list defines labels for the meas_type
  /// \param[in] ues if not empty, then measure meas_info_item for the listed UE IDs
  /// \param[in] cell_global_id if present measure meas_info_item within the cell scope
  /// \param[out] items contains measruement records (if ues is not empty, then one record for each UE)
  /// \return Returns True if measurement collection was successful
  virtual bool get_meas_data(const asn1::e2sm::meas_type_c&               meas_type,
                             const asn1::e2sm::label_info_list_l          label_info_list,
                             const std::vector<asn1::e2sm::ue_id_c>&      ues,
                             const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                             std::vector<asn1::e2sm::meas_record_item_c>& items) = 0;

  /// \brief Tells the provider that a stream of periodic reports with the given measurements starts.
  ///
  /// A stream is one reader of the measurements with its own report period. A provider that keeps cumulative
  /// counters measures each stream from the previous report of that stream.
  /// \param[in] stream_id identifier of the stream, unique among the streams that exist
  /// \param[in] level the level of the measurements of the reports (E2_Node or UE)
  /// \param[in] meas_names names of the measurements of the reports
  /// \return Returns False if the provider cannot start a source of one of the measurements
  virtual bool start_stream(uint64_t stream_id, e2sm_kpm_metric_level_enum level, span<const std::string> meas_names)
  {
    return true;
  }

  /// \brief Tells the provider that a stream of periodic reports with the given measurements and labels starts.
  /// \param[in] label_masks for each measurement of \c meas_names, the bits of \c e2sm_kpm_label_enum of the fields
  /// of all of its labels. A provider that has a source for a label only starts it for a stream that asks for it.
  virtual bool start_stream(uint64_t                   stream_id,
                            e2sm_kpm_metric_level_enum level,
                            span<const std::string>    meas_names,
                            span<const uint32_t>       label_masks)
  {
    return start_stream(stream_id, level, meas_names);
  }

  /// \brief Tells the provider that a stream ended.
  virtual void stop_stream(uint64_t stream_id) {}

  /// \brief Tells the provider that the measurements collected until \c end_collection() are one report of the stream.
  virtual void begin_collection(uint64_t stream_id) {}

  /// \brief Tells the provider that the report of the stream is complete.
  virtual void end_collection(uint64_t stream_id) {}

  /// \brief Returns the bin ranges that the node defines for a distribution measurement.
  /// \return Returns nullptr if the node defines no bins for the measurement
  virtual const asn1::e2sm::bin_range_definition_s* get_bin_range_definition(const std::string& meas_name)
  {
    return nullptr;
  }
};

} // namespace ocudu
