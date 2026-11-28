// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "allocation_counter.h"
#include <atomic>
#include <cerrno>
#include <cstddef>

// The C library keeps its allocator reachable under these names, which lets the replacements below forward to it.
extern "C" {
void* __libc_malloc(size_t size);
void* __libc_calloc(size_t count, size_t size);
void* __libc_realloc(void* pointer, size_t size);
void* __libc_memalign(size_t alignment, size_t size);
void  __libc_free(void* pointer);
}

namespace {

thread_local uint64_t thread_allocations = 0;
thread_local uint64_t thread_allocated   = 0;
std::atomic<uint64_t> process_allocations{0};

inline void count(size_t size) noexcept
{
  ++thread_allocations;
  thread_allocated += size;
  process_allocations.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

extern "C" {

void* malloc(size_t size)
{
  count(size);
  return __libc_malloc(size);
}

void* calloc(size_t count_, size_t size)
{
  count(count_ * size);
  return __libc_calloc(count_, size);
}

void* realloc(void* pointer, size_t size)
{
  count(size);
  return __libc_realloc(pointer, size);
}

void* aligned_alloc(size_t alignment, size_t size)
{
  count(size);
  return __libc_memalign(alignment, size);
}

void* memalign(size_t alignment, size_t size)
{
  count(size);
  return __libc_memalign(alignment, size);
}

int posix_memalign(void** out, size_t alignment, size_t size)
{
  count(size);
  void* pointer = __libc_memalign(alignment, size);
  if (pointer == nullptr) {
    return ENOMEM;
  }
  *out = pointer;
  return 0;
}

void free(void* pointer)
{
  __libc_free(pointer);
}

} // extern "C"

using namespace ocudu::dapp::bench;

uint64_t allocation_counter::thread_count() noexcept
{
  return thread_allocations;
}

uint64_t allocation_counter::thread_bytes() noexcept
{
  return thread_allocated;
}

uint64_t allocation_counter::process_count() noexcept
{
  return process_allocations.load(std::memory_order_relaxed);
}
