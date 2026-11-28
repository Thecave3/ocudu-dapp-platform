// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e3_isac_vectors.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include <cmath>
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::dapp::e3;

namespace {

std::string hex(const std::vector<uint8_t>& bytes)
{
  static const char* digits = "0123456789abcdef";
  std::string        out;
  for (const uint8_t byte : bytes) {
    out += digits[byte >> 4U];
    out += digits[byte & 15U];
  }
  return out;
}

} // namespace

TEST(dapp_e3_isac_codec, every_message_of_the_service_model_round_trips)
{
  // Function data.
  {
    const isac_function_data data    = isac_vectors::function_data();
    auto                     encoded = isac_codec::encode(data);
    ASSERT_TRUE(encoded) << encoded.detail;
    auto decoded = isac_codec::decode_function(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    ASSERT_EQ(decoded.value->products.size(), data.products.size());
    EXPECT_EQ(decoded.value->products[1].name, "powerSpectrum");
    EXPECT_EQ(decoded.value->products[1].hard_floor_interval_us, std::optional<uint32_t>(1000));
    ASSERT_EQ(decoded.value->cells.size(), 1U);
    const auto& cell = decoded.value->cells[0];
    EXPECT_EQ(cell.carrier_frequency_hz, std::optional<uint64_t>(3'619'200'000ULL));
    EXPECT_EQ(cell.array.layout, isac_array_layout::uniform_linear);
    ASSERT_EQ(cell.array.ports.size(), 2U);
    EXPECT_FALSE(cell.array.ports[0].position.has_value());
    ASSERT_TRUE(cell.array.ports[1].position.has_value());
    EXPECT_DOUBLE_EQ(cell.array.ports[1].position->x, 0.0414);
    EXPECT_EQ(cell.array.ports[1].calibration, isac_calibration_state::unknown);
    ASSERT_TRUE(cell.budget.has_value());
    EXPECT_EQ(cell.budget->maximum_muted_permille, 100);
    ASSERT_EQ(decoded.value->tasks.size(), 2U);
    EXPECT_TRUE(decoded.value->tasks[1].slot_targeted);
    EXPECT_EQ(decoded.value->tasks[1].quietness, std::vector<isac_quietness>{isac_quietness::no_new_uplink_data});
    EXPECT_EQ(hex(*encoded.value), isac_vectors::function_data_hex);
  }
  // Subscription data.
  {
    const isac_subscription_data data    = isac_vectors::subscription_data();
    auto                         encoded = isac_codec::encode(data);
    ASSERT_TRUE(encoded) << encoded.detail;
    auto decoded = isac_codec::decode_subscription(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    ASSERT_EQ(decoded.value->configs.size(), 2U);
    EXPECT_EQ(decoded.value->configs[0].frequency_resolution,
              std::optional<isac_frequency_resolution>(isac_frequency_resolution::resource_block));
    EXPECT_EQ(decoded.value->configs[0].drop_policy, isac_drop_policy::coalesce_latest);
    EXPECT_EQ(decoded.value->configs[1].ue_filter, (std::vector<uint16_t>{0x4601, 0x4602}));
    EXPECT_EQ(decoded.value->configs[1].nof_delay_bins, std::optional<uint16_t>(64));
    EXPECT_EQ(decoded.value->configs[1].threshold_db, std::optional<double>(9.5));
    EXPECT_EQ(hex(*encoded.value), isac_vectors::subscription_data_hex);
  }
  // Tasks and their outcome.
  {
    auto encoded = isac_codec::encode(isac_vectors::quiet_window_task());
    ASSERT_TRUE(encoded) << encoded.detail;
    auto decoded = isac_codec::decode_task(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(decoded.value->cell, std::optional<uint16_t>(0));
    const auto& window = std::get<isac_quiet_window>(decoded.value->task);
    ASSERT_EQ(window.prb_ranges.size(), 2U);
    EXPECT_EQ(window.prb_ranges[1].first_prb, 40);
    EXPECT_EQ(window.prb_ranges[1].nof_prbs, 6);
    EXPECT_EQ(hex(*encoded.value), isac_vectors::quiet_window_task_hex);

    encoded = isac_codec::encode(isac_vectors::sensing_schedule_task());
    ASSERT_TRUE(encoded) << encoded.detail;
    decoded = isac_codec::decode_task(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_FALSE(decoded.value->cell.has_value());
    EXPECT_EQ(std::get<isac_sensing_schedule>(decoded.value->task).period_slots, 160);
    EXPECT_EQ(hex(*encoded.value), isac_vectors::sensing_schedule_task_hex);

    isac_task_request sounding;
    sounding.task = isac_sounding_request{isac_sounding_signal::uplink_sounding, 0x4601, 8, 20};
    encoded       = isac_codec::encode(sounding);
    ASSERT_TRUE(encoded) << encoded.detail;
    decoded = isac_codec::decode_task(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(std::get<isac_sounding_request>(decoded.value->task).nof_occasions, 8);

    auto outcome = isac_codec::encode(isac_vectors::task_outcome());
    ASSERT_TRUE(outcome) << outcome.detail;
    auto read = isac_codec::decode_outcome(*outcome.value);
    ASSERT_TRUE(read) << read.detail;
    EXPECT_EQ(read.value->result, isac_task_result::budget_exceeded);
    EXPECT_EQ(read.value->muted_permille, std::optional<uint16_t>(130));
    EXPECT_EQ(read.value->budget_permille, std::optional<uint16_t>(100));
    EXPECT_EQ(hex(*outcome.value), isac_vectors::task_outcome_hex);
  }
}

TEST(dapp_e3_isac_codec, every_product_round_trips_with_its_tensor)
{
  for (const auto& indication : isac_vectors::products()) {
    auto encoded = isac_codec::encode(indication);
    ASSERT_TRUE(encoded) << encoded.detail;
    auto decoded = isac_codec::decode_indication(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(decoded.value->kind, indication.kind);
    EXPECT_EQ(decoded.value->product.index(), indication.product.index());
    // A second encoding of what was read gives the same octets.
    auto again = isac_codec::encode(*decoded.value);
    ASSERT_TRUE(again) << again.detail;
    EXPECT_EQ(*again.value, *encoded.value);
  }
  auto encoded = isac_codec::encode(isac_vectors::products()[0]);
  ASSERT_TRUE(encoded);
  EXPECT_EQ(hex(*encoded.value), isac_vectors::iq_grid_hex);
  auto decoded = isac_codec::decode_indication(*encoded.value);
  ASSERT_TRUE(decoded);
  const auto& grid = std::get<isac_grid_product>(decoded.value->product);
  EXPECT_EQ(grid.header.resource.nof_subcarriers, 4);
  ASSERT_TRUE(grid.expected_use.has_value());
  EXPECT_EQ(grid.expected_use->use[1], isac_expected_use_reserved_quiet);
  ASSERT_EQ(grid.tensor.axes.size(), 3U);
  EXPECT_EQ(grid.tensor.axes[2].kind, isac_axis_kind::subcarrier);
  EXPECT_DOUBLE_EQ(*grid.tensor.axes[2].step, 30000.0);
  EXPECT_EQ(grid.tensor.data.size(), 64U);

  encoded = isac_codec::encode(isac_vectors::products()[6]);
  ASSERT_TRUE(encoded);
  EXPECT_EQ(hex(*encoded.value), isac_vectors::detections_hex);
}

TEST(dapp_e3_isac_codec, a_large_tensor_and_a_tensor_by_reference_are_encoded)
{
  isac_indication indication = isac_vectors::products()[0];
  auto&           grid       = std::get<isac_grid_product>(indication.product);
  grid.tensor.axes[2].size   = 3276;
  grid.tensor.axes[1].size   = 14;
  grid.tensor.data.assign(2U * 14U * 3276U * 8U, 0x5a);
  auto encoded = isac_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = isac_codec::decode_indication(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<isac_grid_product>(decoded.value->product).tensor.data, grid.tensor.data);

  grid.tensor.data.clear();
  encoded = isac_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_LT(encoded.value->size(), 200U);
}

TEST(dapp_e3_isac_codec, malformed_octets_and_values_out_of_range_are_refused)
{
  const std::vector<uint8_t> noise = {0xff, 0xff, 0xff, 0xff, 0xff};
  EXPECT_FALSE(isac_codec::decode_task(noise));
  EXPECT_FALSE(isac_codec::decode_indication(noise));
  EXPECT_FALSE(isac_codec::decode_subscription({}));
  isac_task_request request                                        = isac_vectors::quiet_window_task();
  std::get<isac_quiet_window>(request.task).prb_ranges[0].nof_prbs = 0;
  EXPECT_FALSE(isac_codec::encode(request));
  isac_indication indication                                               = isac_vectors::products()[6];
  std::get<isac_detection_list>(indication.product).detections[0].power_db = std::nan("");
  EXPECT_FALSE(isac_codec::encode(indication));
}
