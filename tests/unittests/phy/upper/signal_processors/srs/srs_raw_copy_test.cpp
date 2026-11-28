// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_raw_copy.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/srs/srs_bandwidth_configuration.h"
#include "ocudu/ran/srs/srs_information.h"
#include <gtest/gtest.h>
#include <vector>
#ifdef ENABLE_CUDA
#include "phy_acceleration_resource_grid_factory.h"
#include <cstdlib>
#include <cuda_runtime.h>
#endif

using namespace ocudu;

namespace {

/// Records of seam srs.raw drained from the registry.
struct collected_records final : seams::seam_record_visitor {
  void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    if (payload.size() != sizeof(seams::srs_raw_record)) {
      return;
    }
    seams::srs_raw_record record;
    std::memcpy(&record, payload.data(), sizeof(record));
    headers.push_back(header);
    records.push_back(record);
  }
  std::vector<seams::seam_record_header> headers;
  std::vector<seams::srs_raw_record>     records;
};

/// Arms seam srs.raw with its bulk area for the life of the object, as the LLC core does.
class armed_srs_raw
{
public:
  armed_srs_raw()
  {
    area = seams::seam_bulk_area::reserve(seams::seam_id::srs_raw, seams::srs_raw_bulk_slots, seams::srs_raw_max_bytes);
    EXPECT_NE(area, nullptr);
    EXPECT_TRUE(seams::seam_registry::instance().arm(seams::seam_id::srs_raw));
    collected_records stale;
    seams::seam_registry::instance().drain(seams::seam_id::srs_raw, stale);
    for (const auto& record : stale.records) {
      area->discard(record.bulk_slot, record.bulk_generation);
    }
  }
  ~armed_srs_raw() { seams::seam_registry::instance().disarm(seams::seam_id::srs_raw); }

  collected_records drain()
  {
    collected_records out;
    seams::seam_registry::instance().drain(seams::seam_id::srs_raw, out);
    return out;
  }

  seams::seam_bulk_area* area = nullptr;
};

srs_estimator_configuration
make_config(unsigned c_srs, unsigned b_srs, tx_comb_size comb, unsigned comb_offset, unsigned freq_shift = 3)
{
  srs_resource_configuration resource;
  resource.nof_antenna_ports   = srs_resource_configuration::one_two_four_enum::one;
  resource.nof_symbols         = srs_nof_symbols::n2;
  resource.start_symbol        = 12;
  resource.configuration_index = c_srs;
  resource.sequence_id         = 7;
  resource.bandwidth_index     = b_srs;
  resource.comb_size           = comb;
  resource.comb_offset         = comb_offset;
  resource.cyclic_shift        = 0;
  resource.freq_position       = 2;
  resource.freq_shift          = freq_shift;
  resource.freq_hopping        = b_srs;
  resource.hopping             = srs_group_or_sequence_hopping::neither;

  srs_estimator_configuration config;
  config.cell_id  = 0;
  config.slot     = slot_point(1, 123, 9);
  config.resource = resource;
  config.ports    = {0, 2, 1};
  return config;
}

/// Value of the resource element of a port, symbol and subcarrier in a slot. The imaginary part tells the slot.
cbf16_t value_of(unsigned port, unsigned symbol, unsigned subc, unsigned slot)
{
  return cbf16_t(cf_t(static_cast<float>(subc) / 4096.0F + static_cast<float>(port * 14 + symbol) / 32.0F,
                      static_cast<float>(slot + 1) / 8.0F));
}

/// Writes every resource element of a grid with \c value_of().
void fill(resource_grid_writer& writer, unsigned nof_ports, unsigned nof_subc, unsigned slot)
{
  std::vector<cbf16_t> symbol(nof_subc);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned l = 0; l != MAX_NSYMB_PER_SLOT; ++l) {
      for (unsigned k = 0; k != nof_subc; ++k) {
        symbol[k] = value_of(port, l, k, slot);
      }
      writer.put(port, l, 0, 1, symbol);
    }
  }
}

/// Checks a copy against \c value_of().
void check_copy(seams::seam_bulk_area& area, const seams::srs_raw_record& record, unsigned slot)
{
  span<const uint8_t> bytes = area.open(record.bulk_slot, record.bulk_generation, record.bulk_bytes);
  ASSERT_FALSE(bytes.empty());
  const auto*    res    = reinterpret_cast<const cbf16_t*>(bytes.data());
  const unsigned nof_re = record.nof_prbs * NOF_SUBCARRIERS_PER_RB;
  ASSERT_EQ(record.bulk_bytes, record.nof_rx_ports * record.nof_symbols * nof_re * sizeof(cbf16_t));
  unsigned mismatches = 0;
  for (unsigned i_port = 0; i_port != record.nof_rx_ports; ++i_port) {
    for (unsigned i_symbol = 0; i_symbol != record.nof_symbols; ++i_symbol) {
      for (unsigned i_re = 0; i_re != nof_re; ++i_re) {
        const cbf16_t expected =
            value_of(record.rx_ports[i_port], record.start_symbol + i_symbol, record.start_prb * 12 + i_re, slot);
        const cbf16_t got = res[(i_port * record.nof_symbols + i_symbol) * nof_re + i_re];
        mismatches += (got.real.value() != expected.real.value() or got.imag.value() != expected.imag.value()) ? 1 : 0;
      }
    }
  }
  EXPECT_EQ(mismatches, 0U);
  area.close(record.bulk_slot, record.bulk_generation);
}

} // namespace

// The PRBs of the copy are those that hold the SRS of TS 38.211, Section 6.4.1.4.3: from the PRB of k0 for
// m_SRS,b PRBs, every subcarrier of the comb inside them.
TEST(srs_raw_copy, geometry_covers_the_sounded_subcarriers)
{
  for (unsigned c_srs : {0U, 9U, 20U, 41U, 61U}) {
    for (unsigned b_srs : {0U, 1U, 3U}) {
      for (auto comb : {tx_comb_size::n2, tx_comb_size::n4}) {
        for (unsigned comb_offset = 0; comb_offset != static_cast<unsigned>(comb); ++comb_offset) {
          const srs_estimator_configuration config   = make_config(c_srs, b_srs, comb, comb_offset);
          const srs_information             info     = get_srs_information(config.resource, 0);
          const srs_raw_copy_geometry       geometry = get_srs_raw_copy_geometry(config.resource, 273);
          const auto                        bw       = srs_configuration_get(c_srs, b_srs);
          ASSERT_TRUE(bw.has_value());
          SCOPED_TRACE(fmt::format("C_SRS {} B_SRS {} K_TC {} offset {}", c_srs, b_srs, unsigned(comb), comb_offset));
          if (geometry.nof_prbs == 0) {
            // The SRS does not fit a carrier of 273 PRBs with this frequency position.
            EXPECT_GT(info.mapping_initial_subcarrier + info.sequence_length * info.comb_size, 273U * 12U);
            continue;
          }
          EXPECT_EQ(geometry.initial_subcarrier, info.mapping_initial_subcarrier);
          if (bw->m_srs > 255) {
            EXPECT_TRUE(geometry.whole_carrier);
            EXPECT_EQ(geometry.start_prb, 0U);
            EXPECT_EQ(geometry.nof_prbs, 273U);
            continue;
          }
          EXPECT_EQ(geometry.nof_prbs, bw->m_srs);
          const unsigned first = info.mapping_initial_subcarrier;
          const unsigned last  = first + (info.sequence_length - 1) * info.comb_size;
          EXPECT_GE(first, geometry.start_prb * 12);
          EXPECT_LT(last, (geometry.start_prb + geometry.nof_prbs) * 12);
          EXPECT_FALSE(geometry.whole_carrier);
        }
      }
    }
  }
  // 272 PRBs from PRB 1 do not fit a section header: the copy covers the carrier.
  const srs_raw_copy_geometry wide =
      get_srs_raw_copy_geometry(make_config(63, 0, tx_comb_size::n2, 0, 1).resource, 273);
  EXPECT_TRUE(wide.whole_carrier);
  EXPECT_EQ(wide.start_prb, 0U);
  EXPECT_EQ(wide.nof_prbs, 273U);
}

// The copy of a host grid holds the resource elements of the configured ports and symbols over the PRBs of the SRS, in
// the order of the ports of the configuration.
TEST(srs_raw_copy, a_host_grid_is_copied_exactly)
{
  armed_srs_raw armed;
  ASSERT_NE(armed.area, nullptr);
  auto grid = create_resource_grid_factory()->create(3, MAX_NSYMB_PER_SLOT, 273 * 12);
  fill(grid->get_writer(), 3, 273 * 12, 0);

  const srs_estimator_configuration config = make_config(41, 1, tx_comb_size::n4, 3);
  ASSERT_TRUE(emit_srs_raw_copy(grid->get_reader(), config, to_rnti(0x4601)));
  collected_records got = armed.drain();
  ASSERT_EQ(got.records.size(), 1U);
  const auto& record = got.records[0];
  EXPECT_EQ(got.headers[0].rnti, 0x4601);
  EXPECT_EQ(got.headers[0].cell, 0);
  EXPECT_EQ(got.headers[0].sfn, 123);
  EXPECT_EQ(got.headers[0].slot, 9);
  EXPECT_EQ(got.headers[0].numerology, 1);
  EXPECT_EQ(record.nof_rx_ports, 3);
  EXPECT_EQ(record.rx_ports[0], 0);
  EXPECT_EQ(record.rx_ports[1], 2);
  EXPECT_EQ(record.rx_ports[2], 1);
  EXPECT_EQ(record.start_symbol, 12);
  EXPECT_EQ(record.nof_symbols, 2);
  EXPECT_EQ(record.comb_size, 4);
  EXPECT_EQ(record.comb_offset, 3);
  EXPECT_EQ(record.grid_prbs, 273);
  EXPECT_EQ(record.flags, 0);
  check_copy(*armed.area, record, 0);

  // A carrier of 273 PRBs sounded over 272: the copy covers the carrier.
  ASSERT_TRUE(emit_srs_raw_copy(grid->get_reader(), make_config(63, 0, tx_comb_size::n2, 1, 1), to_rnti(0x4602)));
  got = armed.drain();
  ASSERT_EQ(got.records.size(), 1U);
  EXPECT_EQ(got.records[0].flags & seams::srs_raw_record::flag_whole_carrier,
            seams::srs_raw_record::flag_whole_carrier);
  EXPECT_EQ(got.records[0].nof_prbs, 273);
  check_copy(*armed.area, got.records[0], 0);
  EXPECT_EQ(armed.area->nof_busy(), 0U);
}

// The copy is bounded: when no slot of the bulk area is free, nothing is copied and no record is made.
TEST(srs_raw_copy, a_full_bulk_area_drops_the_copy)
{
  armed_srs_raw armed;
  ASSERT_NE(armed.area, nullptr);
  auto grid = create_resource_grid_factory()->create(3, MAX_NSYMB_PER_SLOT, 51 * 12);
  fill(grid->get_writer(), 3, 51 * 12, 0);
  const srs_estimator_configuration config = make_config(9, 0, tx_comb_size::n2, 0);

  std::vector<seams::seam_bulk_area::lease> held;
  while (auto lease = armed.area->acquire(64)) {
    held.push_back(*lease);
  }
  const uint64_t exhausted = armed.area->stats().exhausted;
  EXPECT_FALSE(emit_srs_raw_copy(grid->get_reader(), config, to_rnti(0x4601)));
  EXPECT_EQ(armed.area->stats().exhausted, exhausted + 1);
  EXPECT_TRUE(armed.drain().records.empty());
  for (const auto& lease : held) {
    armed.area->cancel(lease);
  }
  EXPECT_EQ(armed.area->nof_busy(), 0U);
  EXPECT_TRUE(emit_srs_raw_copy(grid->get_reader(), config, to_rnti(0x4601)));
  collected_records got = armed.drain();
  ASSERT_EQ(got.records.size(), 1U);
  check_copy(*armed.area, got.records[0], 0);
}

// A record that the ring does not take gives its slot back.
TEST(srs_raw_copy, a_filtered_record_releases_its_slot)
{
  armed_srs_raw armed;
  ASSERT_NE(armed.area, nullptr);
  auto grid = create_resource_grid_factory()->create(3, MAX_NSYMB_PER_SLOT, 51 * 12);
  fill(grid->get_writer(), 3, 51 * 12, 0);
  seams::seam_filter filter;
  filter.rnti = 0x4700;
  seams::seam_registry::instance().set_filter(seams::seam_id::srs_raw, filter);
  EXPECT_FALSE(emit_srs_raw_copy(grid->get_reader(), make_config(9, 0, tx_comb_size::n2, 0), to_rnti(0x4601)));
  seams::seam_registry::instance().set_filter(seams::seam_id::srs_raw, {});
  EXPECT_EQ(armed.area->nof_busy(), 0U);
  EXPECT_TRUE(armed.drain().records.empty());
}

#ifdef ENABLE_CUDA

namespace {

/// Writes the content of a host grid into a CUDA-visible grid from the device, as the fronthaul decompression does.
::testing::AssertionResult write_grid_from_device(resource_grid& grid, const resource_grid_reader& source)
{
  cudaStream_t stream = nullptr;
  if (cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess) {
    return ::testing::AssertionFailure() << "no stream";
  }
  resource_grid_writer& writer      = grid.get_writer();
  const unsigned        nof_ports   = source.get_nof_ports();
  const unsigned        nof_symbols = source.get_nof_symbols();
  const unsigned        nof_subc    = source.get_nof_subc();
  std::vector<cbf16_t>  payload(static_cast<size_t>(nof_ports) * nof_symbols * nof_subc);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      span<const cbf16_t> view = source.get_view(port, symbol);
      std::copy(
          view.begin(), view.end(), payload.begin() + (static_cast<size_t>(port) * nof_symbols + symbol) * nof_subc);
    }
  }
  ::testing::AssertionResult result = ::testing::AssertionSuccess();
  if (!writer.prepare_device_grid_mapping(stream)) {
    result = ::testing::AssertionFailure() << "prepare_device_grid_mapping failed";
  } else if (cudaMemcpyAsync(writer.get_device_grid_bf16(),
                             payload.data(),
                             payload.size() * sizeof(cbf16_t),
                             cudaMemcpyHostToDevice,
                             stream) != cudaSuccess ||
             !writer.on_device_grid_mapping_enqueued(stream)) {
    result = ::testing::AssertionFailure() << "device write failed";
  } else if (cudaStreamSynchronize(stream) != cudaSuccess) {
    result = ::testing::AssertionFailure() << "device write did not complete";
  }
  cudaStreamDestroy(stream);
  return result;
}

std::unique_ptr<resource_grid> create_cuda_visible_grid(unsigned nof_ports, unsigned nof_subc)
{
  // Request a managed grid explicitly, so that the CUDA-visible path is covered on discrete GPUs too.
  const char* previous = std::getenv("OCUDU_UL_CUDA_VISIBLE_GRID");
  std::string saved    = previous != nullptr ? previous : "";
  ::setenv("OCUDU_UL_CUDA_VISIBLE_GRID", "managed", 1);
  auto factory = create_phy_acceleration_resource_grid_factory(
      create_resource_grid_factory(), phy_acceleration_resource_grid_direction::uplink, true);
  auto grid = factory != nullptr ? factory->create(nof_ports, MAX_NSYMB_PER_SLOT, nof_subc) : nullptr;
  if (previous != nullptr) {
    ::setenv("OCUDU_UL_CUDA_VISIBLE_GRID", saved.c_str(), 1);
  } else {
    ::unsetenv("OCUDU_UL_CUDA_VISIBLE_GRID");
  }
  return grid;
}

} // namespace

// A pooled CUDA-visible grid is reused slot after slot without a clear, and a reader of the slot staged a device
// snapshot of it before the SRS arrived. The copy holds the resource elements of the current slot, whether a GPU
// producer (the fronthaul decompression) or the host wrote them.
TEST(srs_raw_copy, a_reused_cuda_visible_grid_is_copied_at_its_current_slot)
{
  int nof_devices = 0;
  if (cudaGetDeviceCount(&nof_devices) != cudaSuccess or nof_devices == 0) {
    GTEST_SKIP() << "No CUDA device.";
  }
  armed_srs_raw armed;
  ASSERT_NE(armed.area, nullptr);
  constexpr unsigned nof_subc = 273 * 12;
  auto               grid     = create_cuda_visible_grid(3, nof_subc);
  ASSERT_NE(grid, nullptr);
  ASSERT_TRUE(grid->get_reader().supports_device_grid_reading());
  auto source = create_resource_grid_factory()->create(3, MAX_NSYMB_PER_SLOT, nof_subc);

  const srs_estimator_configuration config = make_config(41, 1, tx_comb_size::n4, 1);
  for (unsigned slot = 1; slot != 7; ++slot) {
    SCOPED_TRACE(fmt::format("slot {}", slot));
    // An earlier reader of the slot takes a device snapshot before the SRS is in the grid.
    ASSERT_TRUE(grid->get_reader().stage_owned_snapshot_from_host());
    if (slot % 2 == 1) {
      fill(source->get_writer(), 3, nof_subc, slot);
      ASSERT_TRUE(write_grid_from_device(*grid, source->get_reader()));
    } else {
      fill(grid->get_writer(), 3, nof_subc, slot);
    }
    ASSERT_TRUE(emit_srs_raw_copy(grid->get_reader(), config, to_rnti(0x4601)));
    collected_records got = armed.drain();
    ASSERT_EQ(got.records.size(), 1U);
    EXPECT_EQ(got.records[0].flags & seams::srs_raw_record::flag_cuda_visible_grid,
              seams::srs_raw_record::flag_cuda_visible_grid);
    check_copy(*armed.area, got.records[0], slot);
  }
  EXPECT_EQ(armed.area->nof_busy(), 0U);
}

#endif // ENABLE_CUDA
