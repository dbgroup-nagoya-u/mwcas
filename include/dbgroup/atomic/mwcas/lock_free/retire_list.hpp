/*
 * Copyright 2026 Database Group, Nagoya University
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef DBGROUP_ATOMIC_MWCAS_LOCK_FREE_RETIRE_LIST_HPP_
#define DBGROUP_ATOMIC_MWCAS_LOCK_FREE_RETIRE_LIST_HPP_

// C++ standard libraries
#include <atomic>
#include <deque>
#include <span>
#include <stdexcept>
#include <utility>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/thread/id_manager.hpp>
#include <dbgroup/types.hpp>

namespace dbgroup::atomic::mwcas::lock_free
{
/**
 * @brief A class for retaining completed descriptors until stale helpers have
 * left them.
 *
 * Each thread uses the list that corresponds to its thread ID. If a thread
 * exits, the next thread with the same ID takes over the list. Since the
 * reservation of thread IDs synchronizes these threads, lists need no locks.
 *
 * @tparam Descriptor A class of descriptors.
 * @note This class does not release its lists in a destructor. If a program
 * exits without calling `ReleaseAll`, the OS reclaims them.
 */
template <class Descriptor>
class RetireLists
{
 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  constexpr RetireLists() = default;

  RetireLists(const RetireLists&) = delete;
  RetireLists(RetireLists&&) = delete;

  auto operator=(const RetireLists&) -> RetireLists& = delete;
  auto operator=(RetireLists&&) -> RetireLists& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~RetireLists() = default;

  /*##########################################################################*
   * Public APIs
   *##########################################################################*/

  /**
   * @brief Allocate lists for all the thread IDs.
   *
   * @note Call `ReleaseAll` before calling this function again.
   */
  void
  Allocate()
  {
    const auto thread_num = ::dbgroup::thread::IDManager::GetMaxThreadNum();
    lists_ = {new List[thread_num]{}, thread_num};
  }

  /**
   * @brief Retain a completed descriptor.
   *
   * If the number of retained descriptors reaches a certain threshold, this
   * function passes expired ones to GC.
   *
   * @tparam GC A class of garbage collectors.
   * @tparam Finalizer A class of functions to finalize descriptors.
   * @param desc A completed descriptor.
   * @param gc A garbage collector.
   * @param finalize A function called just before releasing each descriptor.
   * @exception `std::out_of_range` if the ID of the current thread is not less
   * than the maximum number of threads when the lists were allocated.
   */
  template <class GC, class Finalizer>
  void
  Retire(  //
      Descriptor* const desc,
      GC& gc,
      const Finalizer& finalize)
  {
    const auto id = ::dbgroup::thread::IDManager::GetThreadID();
    if (id >= lists_.size()) [[unlikely]] {
      throw std::out_of_range{"RetireLists: The thread ID exceeded the capacity."};
    }

    auto& descs = lists_[id].descs;
    if (descs.size() >= Descriptor::kMaxReusableDescriptors) {
      const auto min_epoch = gc.GetMinEpoch();
      while (!descs.empty() && descs.front().second < min_epoch) {
        auto* const expired = descs.front().first;
        finalize(expired);
        gc.template AddGarbage<Descriptor>(expired);
        descs.pop_front();
      }
    }
    std::atomic_thread_fence(kSeqCst);  // read the epoch after completing the descriptor
    descs.emplace_back(desc, gc.GetCurrentEpoch());
  }

  /**
   * @brief Release all the retained descriptors and lists.
   *
   * @tparam Finalizer A class of functions to finalize descriptors.
   * @param finalize A function called just before releasing each descriptor.
   * @note This function does not wait for epochs, so call it after all the
   * threads finish their operations.
   */
  template <class Finalizer>
  void
  ReleaseAll(  //
      const Finalizer& finalize)
  {
    for (auto& list : lists_) {
      for (auto& [desc, epoch] : list.descs) {
        finalize(desc);
        delete desc;
      }
    }
    delete[] lists_.data();
    lists_ = {};
  }

 private:
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  /**
   * @brief A list of completed descriptors in each thread.
   *
   */
  struct alignas(kCacheLineSize) List {
    /// @brief Completed descriptors and their completed epochs.
    std::deque<std::pair<Descriptor*, Serial64_t>> descs{};
  };

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief Lists indexed by thread IDs.
  std::span<List> lists_{};
};

}  // namespace dbgroup::atomic::mwcas::lock_free

#endif  // DBGROUP_ATOMIC_MWCAS_LOCK_FREE_RETIRE_LIST_HPP_
