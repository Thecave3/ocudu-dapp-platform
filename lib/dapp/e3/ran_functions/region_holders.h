// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include <cstdint>
#include <map>
#include <memory>

namespace ocudu::dapp::e3 {

/// \brief Shared regions of a RAN function, one per holder (\c e3_subscription_context::region_owner).
///
/// A region lives while a subscription of its holder uses it.
template <typename T>
class region_holders
{
public:
  /// Returns the region of a holder, or null when it has none.
  std::shared_ptr<T> find(uint64_t owner)
  {
    for (auto it = regions.begin(); it != regions.end();) {
      it = it->second.expired() ? regions.erase(it) : std::next(it);
    }
    const auto found = regions.find(owner);
    return found != regions.end() ? found->second.lock() : nullptr;
  }

  void set(uint64_t owner, const std::shared_ptr<T>& region) { regions[owner] = region; }

private:
  std::map<uint64_t, std::weak_ptr<T>> regions;
};

} // namespace ocudu::dapp::e3
