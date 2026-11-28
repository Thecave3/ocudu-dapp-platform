// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Bulk plane of the E2 agent over the sealed regions and the data channel of the E3 agent.

#include "ocudu/dapp/e3/data_channel.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/e2/e2_bulk.h"
#include "ocudu/support/io/unique_fd.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

using namespace ocudu;
using namespace ocudu::dapp::e3;

namespace {

/// State of the plane that its sessions and writers share. Every member but the counters is guarded by the mutex.
struct plane_state {
  e2_bulk_plane_config             config;
  std::mutex                       mutex;
  std::unique_ptr<e3_data_channel> channel;
  std::string                      path;
  unique_fd                        wake;

  /// A region of one RAN function for one RIC, and whether the data channel sent its descriptor.
  struct region_entry {
    uint64_t                          association_id = 0;
    std::shared_ptr<e3_shared_region> region;
    bool                              granted = false;
  };
  std::vector<region_entry> regions;
  uint64_t                  region_bytes = 0;
  uint64_t                  next_region  = 1;
  uint64_t                  next_session = 1;

  std::atomic<uint64_t> sessions_opened{0};
  std::atomic<uint64_t> regions_made{0};
  std::atomic<uint64_t> regions_refused{0};
  std::atomic<uint64_t> rows_written{0};
  std::atomic<uint64_t> rows_unavailable{0};

  /// Wakes the worker, which grants the regions that wait for their RIC.
  void notify() const noexcept
  {
    uint64_t                 one     = 1;
    [[maybe_unused]] ssize_t written = ::write(wake.value(), &one, sizeof(one));
  }

  /// Sends the descriptors of the regions whose RIC holds an authenticated connection. Called with the mutex held.
  void grant_pending() noexcept
  {
    for (region_entry& entry : regions) {
      if (not entry.granted and channel->connected(entry.association_id)) {
        entry.granted = channel->grant(entry.association_id, entry.region);
      }
    }
  }
};

class writer_impl final : public e2_bulk_writer
{
public:
  writer_impl(std::shared_ptr<plane_state>      state_,
              std::shared_ptr<e3_shared_region> region_,
              uint64_t                          association_id_,
              uint16_t                          ran_function_id_) :
    state(std::move(state_)),
    region(std::move(region_)),
    association_id(association_id_),
    ran_function_id(ran_function_id_)
  {
  }

  ~writer_impl() override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    auto                        it = std::find_if(
        state->regions.begin(), state->regions.end(), [this](const auto& entry) { return entry.region == region; });
    if (it == state->regions.end()) {
      return;
    }
    if (it->granted) {
      state->channel->revoke(association_id, region->name());
    }
    state->region_bytes -= region->size();
    state->regions.erase(it);
    // A reader that still maps the region discards every row from now on.
    region->retire();
  }

  size_t maximum_bytes() const noexcept override { return state->config.row_bytes; }

  std::optional<e2_bulk_reference> write(span<const uint8_t> message) noexcept override
  {
    std::lock_guard<std::mutex> lock(write_mutex);
    if (message.size() > state->config.row_bytes or not region->next_row_free()) {
      state->rows_unavailable.fetch_add(1, std::memory_order_relaxed);
      return std::nullopt;
    }
    std::optional<e3_shared_region_write> written = region->write(++sequence, 0, ran_function_id, 0, message);
    if (not written.has_value()) {
      state->rows_unavailable.fetch_add(1, std::memory_order_relaxed);
      return std::nullopt;
    }
    state->rows_written.fetch_add(1, std::memory_order_relaxed);
    e2_bulk_reference out;
    out.region_name     = region->name();
    out.row_index       = written->row_index;
    out.byte_offset     = static_cast<uint32_t>(written->byte_offset);
    out.byte_length     = static_cast<uint32_t>(written->byte_length);
    out.generation      = written->generation;
    out.lease_expiry_ns = written->lease_expiry_ns;
    return out;
  }

private:
  std::shared_ptr<plane_state>      state;
  std::shared_ptr<e3_shared_region> region;
  const uint64_t                    association_id;
  const uint16_t                    ran_function_id;
  /// A region has one writer at a time: the actions of a RIC on one function may report from several threads.
  std::mutex write_mutex;
  uint64_t   sequence = 0;
};

class session_impl final : public e2_bulk_session
{
public:
  session_impl(std::shared_ptr<plane_state>        state_,
               uint64_t                            association_id_,
               uint16_t                            ric_index_,
               std::optional<uid_t>                required_uid_,
               const dapp::management::identifier& token_) :
    state(std::move(state_)),
    association_id(association_id_),
    ric_index(ric_index_),
    required_uid(required_uid_),
    token(token_),
    issued(std::chrono::steady_clock::now())
  {
  }

  ~session_impl() override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    // The token, the connection and the descriptors of the session end. The writers that outlive the session retire
    // their regions when they go.
    state->channel->close_peer(association_id);
    for (auto& entry : state->regions) {
      if (entry.association_id == association_id) {
        entry.granted = false;
        // No grant reaches a session that is gone: the association identifier is not reused.
      }
    }
  }

  bool connected() const noexcept override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->channel->connected(association_id);
  }

  e2_bulk_data_channel offer() override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    const auto                  now = std::chrono::steady_clock::now();
    if (not state->channel->connected(association_id) and now - issued >= state->config.token_lifetime) {
      // The RIC did not connect in time: a new token admits it.
      std::optional<dapp::management::identifier> fresh =
          state->channel->issue_token(association_id, ric_index, required_uid);
      if (fresh.has_value()) {
        token  = *fresh;
        issued = now;
      }
    }
    e2_bulk_data_channel out;
    out.path            = state->path;
    out.token           = token.bytes;
    out.peer_identifier = ric_index;
    return out;
  }

  std::shared_ptr<e2_bulk_writer> writer(uint16_t ran_function_id) override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    auto                        found = writers.find(ran_function_id);
    if (found != writers.end()) {
      if (std::shared_ptr<e2_bulk_writer> existing = found->second.lock()) {
        return existing;
      }
    }
    e3_shared_region_config region_cfg;
    region_cfg.name = "e2-ric" + std::to_string(ric_index) + "-f" + std::to_string(ran_function_id) + "-" +
                      std::to_string(state->next_region++);
    region_cfg.row_payload_bytes = state->config.row_bytes;
    region_cfg.nof_rows          = state->config.rows;
    region_cfg.row_retention     = state->config.row_retention;
    // The size of a region follows from its geometry: the budget is checked before the memory is taken.
    const uint64_t expected = 64 + uint64_t{state->config.rows} * (64 + state->config.row_bytes);
    if (state->region_bytes + expected > state->config.budget_bytes) {
      state->regions_refused.fetch_add(1, std::memory_order_relaxed);
      return nullptr;
    }
    auto [region, error] = e3_shared_region::create(region_cfg);
    if (region == nullptr) {
      state->regions_refused.fetch_add(1, std::memory_order_relaxed);
      return nullptr;
    }
    std::shared_ptr<e3_shared_region> shared_region = std::move(region);
    state->region_bytes += shared_region->size();
    state->regions.push_back({association_id, shared_region, false});
    state->regions_made.fetch_add(1, std::memory_order_relaxed);
    state->grant_pending();
    auto out                 = std::make_shared<writer_impl>(state, shared_region, association_id, ran_function_id);
    writers[ran_function_id] = out;
    return out;
  }

private:
  std::shared_ptr<plane_state>                      state;
  const uint64_t                                    association_id;
  const uint16_t                                    ric_index;
  const std::optional<uid_t>                        required_uid;
  dapp::management::identifier                      token;
  std::chrono::steady_clock::time_point             issued;
  std::map<uint16_t, std::weak_ptr<e2_bulk_writer>> writers;
};

class plane_impl final : public e2_bulk_plane
{
public:
  explicit plane_impl(std::shared_ptr<plane_state> state_) : state(std::move(state_))
  {
    worker = std::thread([this]() { run(); });
  }

  ~plane_impl() override
  {
    stopping.store(true);
    state->notify();
    worker.join();
    std::lock_guard<std::mutex> lock(state->mutex);
    state->channel->stop();
  }

  std::unique_ptr<e2_bulk_session> open_session(unsigned ric_index, std::optional<uint32_t> required_uid) override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    const uint64_t              association_id = state->next_session++;
    std::optional<uid_t>        uid;
    if (required_uid.has_value()) {
      uid = static_cast<uid_t>(*required_uid);
    }
    std::optional<dapp::management::identifier> token =
        state->channel->issue_token(association_id, static_cast<uint16_t>(ric_index), uid);
    if (not token.has_value()) {
      return nullptr;
    }
    state->sessions_opened.fetch_add(1, std::memory_order_relaxed);
    return std::make_unique<session_impl>(state, association_id, static_cast<uint16_t>(ric_index), uid, *token);
  }

  const std::string& path() const noexcept override { return state->path; }

  size_t maximum_row_bytes() const noexcept override { return state->config.row_bytes; }

  e2_bulk_plane_stats stats() const noexcept override
  {
    e2_bulk_plane_stats out;
    out.sessions_opened  = state->sessions_opened.load(std::memory_order_relaxed);
    out.regions_made     = state->regions_made.load(std::memory_order_relaxed);
    out.regions_refused  = state->regions_refused.load(std::memory_order_relaxed);
    out.rows_written     = state->rows_written.load(std::memory_order_relaxed);
    out.rows_unavailable = state->rows_unavailable.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(state->mutex);
    out.live_regions = static_cast<uint32_t>(state->regions.size());
    out.region_bytes = state->region_bytes;
    return out;
  }

private:
  /// Serves the data channel: hellos, descriptors to send, timeouts. Nothing of it runs on a radio thread.
  void run()
  {
    unique_fd poller(::epoll_create1(EPOLL_CLOEXEC));
    if (not poller.is_open()) {
      return;
    }
    epoll_event event{};
    event.events  = EPOLLIN;
    event.data.fd = state->channel->event_descriptor();
    ::epoll_ctl(poller.value(), EPOLL_CTL_ADD, event.data.fd, &event);
    event.data.fd = state->wake.value();
    ::epoll_ctl(poller.value(), EPOLL_CTL_ADD, event.data.fd, &event);
    while (not stopping.load()) {
      epoll_event ready[2];
      // The timeouts of the channel are of seconds: a wake-up every 100 ms applies them in time.
      const int nof_ready = ::epoll_wait(poller.value(), ready, 2, 100);
      for (int i = 0; i < nof_ready; ++i) {
        if (ready[i].data.fd == state->wake.value()) {
          uint64_t                 value    = 0;
          [[maybe_unused]] ssize_t nof_read = ::read(state->wake.value(), &value, sizeof(value));
        }
      }
      std::lock_guard<std::mutex> lock(state->mutex);
      state->channel->service();
      state->grant_pending();
    }
  }

  std::shared_ptr<plane_state> state;
  std::atomic<bool>            stopping{false};
  std::thread                  worker;
};

} // namespace

std::shared_ptr<e2_bulk_plane> ocudu::create_e2_bulk_plane(const e2_bulk_plane_config& config, std::string* detail)
{
  const auto fail = [detail](std::string text) -> std::shared_ptr<e2_bulk_plane> {
    if (detail != nullptr) {
      *detail = std::move(text);
    }
    return nullptr;
  };
  if (config.rows == 0 or config.row_bytes == 0) {
    return fail("a region needs at least one row of at least one octet");
  }
  auto state    = std::make_shared<plane_state>();
  state->config = config;
  state->wake   = unique_fd(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  if (not state->wake.is_open()) {
    return fail("no event descriptor for the worker of the bulk plane");
  }
  e3_data_channel_config channel_cfg;
  channel_cfg.path = config.path;
  channel_cfg.mode = static_cast<mode_t>(config.mode);
  if (config.allowed_uid.has_value()) {
    channel_cfg.allowed_uid = static_cast<uid_t>(*config.allowed_uid);
  }
  channel_cfg.token_lifetime = config.token_lifetime;
  auto [channel, error]      = e3_data_channel::create(channel_cfg);
  if (channel == nullptr) {
    return fail("the data channel of the bulk plane cannot listen: " + error);
  }
  state->path    = channel->path();
  state->channel = std::move(channel);
  return std::make_shared<plane_impl>(std::move(state));
}
