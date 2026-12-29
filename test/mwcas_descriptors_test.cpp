/*
 * Copyright 2021 Database Group, Nagoya University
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

// the corresponding headers
#include "dbgroup/atomic/mwcas/deadlock_free/mwcas_descriptor.hpp"
#include "dbgroup/atomic/mwcas/lock_free/aopt_descriptor.hpp"
#include "dbgroup/atomic/mwcas/lock_free/casn_descriptor.hpp"
#include "dbgroup/atomic/mwcas/lock_free/mwcas_descriptor.hpp"
#include "dbgroup/atomic/mwcas/lock_free/mwcas_descriptor_weak.hpp"

// C++ standard libraries
#include <algorithm>
#include <array>
#include <barrier>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <mutex>
#include <numeric>
#include <random>
#include <shared_mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/random/zipf.hpp>
#include <dbgroup/thread/id_manager.hpp>

// local sources
#include "common.hpp"
#include "dbgroup/atomic/mwcas/utility.hpp"

namespace dbgroup::atomic::mwcas::test
{
/*############################################################################*
 * Target MwCAS implementations
 *############################################################################*/

using DLFMwCAS = deadlock_free::MwCASDescriptor;
using LFMwCAS = lock_free::MwCASDescriptor;
using LFMwCASWeak = lock_free::MwCASDescriptorWeak;
using CASN = lock_free::CASNDescriptor;
using AOPT = lock_free::AOPTDescriptor;

/*############################################################################*
 * Internal constants
 *############################################################################*/

constexpr size_t kExecNum = 1e6;

constexpr size_t kTargetFieldNum = kMwCASCapacity * kTestThreadNum;

constexpr double kSkewParameter = 0.0;

/*############################################################################*
 * Fixture definitions
 *############################################################################*/

template <class MwCASDesc>
class MwCASDescriptorFixture : public ::testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Target = uint64_t;
  using MwCASTargets = std::vector<size_t>;
  using Zipf = ::dbgroup::random::ApproxZipfDistribution<uint64_t>;

  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  static constexpr size_t kOpsNum = std::is_same_v<MwCASDesc, CASN> ? 2e4 : kExecNum;

  /*##########################################################################*
   * Setup/Teardown
   *##########################################################################*/

  static void
  SetUpTestSuite()
  {
    dbgroup::thread::IDManager::SetMaxThreadNum(dbgroup::kMaxThreadCapacity);
  }

  void
  SetUp() override
  {
    for (size_t i = 0; i < kTargetFieldNum; ++i) {
      target_fields_[i] = 0UL;
    }

    StartGC();
  }

  void
  TearDown() override
  {
    StopGC();
    dbgroup::thread::IDManager::SetMaxThreadNum(dbgroup::kMaxThreadCapacity);
  }

  /*##########################################################################*
   * Functions for verification
   *##########################################################################*/

  void
  VerifyMwCAS(  //
      const size_t thread_num)
  {
    RunMwCAS(thread_num);

    // check the target fields are correctly incremented
    size_t sum = 0;
    for (auto& target : target_fields_) {
      if constexpr (std::is_same_v<MwCASDesc, LFMwCASWeak>) {
        sum += MwCASDesc::template Read<Target>(&target).first;
      } else {
        sum += MwCASDesc::template Read<Target>(&target);
      }
    }

    EXPECT_EQ(kOpsNum * thread_num * kMwCASCapacity, sum);
  }

  /**
   * @brief Verify that MwCAS can swap values of a given class.
   *
   * @tparam T A class of MwCAS targets.
   * @param old_val An initial value of targets.
   * @param new_val A value to be written by MwCAS.
   */
  template <class T>
  void
  VerifySwap(  //
      const T old_val,
      const T new_val)
  {
    std::array<T, kMwCASCapacity> fields{};
    fields.fill(old_val);

    // MwCAS succeeds only when all the targets have expected values
    EXPECT_TRUE(Swap(fields, old_val, new_val));
    EXPECT_FALSE(Swap(fields, old_val, new_val));

    // targets must outlive GC, which this living thread has used
    StopGC();
    for (auto& field : fields) {
      EXPECT_TRUE(ReadValue<T>(std::bit_cast<void*>(&field)) == new_val);
    }
  }

  /**
   * @brief Verify that GC can stop and restart regardless of living threads.
   *
   * @param exit_early A flag for letting threads exit while GC is stopping.
   */
  void
  VerifyStopGC(  //
      const bool exit_early)
  {
    constexpr size_t kRepeatNum = 5;
    const auto targets = GetFixedTargets();

    if (exit_early) {
      for (size_t i = 0; i < kRepeatNum; ++i) {
        std::latch finished{static_cast<std::ptrdiff_t>(kTestThreadNum)};
        std::vector<std::thread> threads{};
        for (size_t t = 0; t < kTestThreadNum; ++t) {
          threads.emplace_back([&] {
            for (size_t j = 0; j < kSmallOpsNum; ++j) MwCAS(targets);
            finished.count_down();
          });
        }
        finished.wait();
        StopGC();
        VerifyRawFields(targets, (i + 1) * kTestThreadNum * kSmallOpsNum);
        StartGC();
        for (auto&& t : threads) t.join();
      }
    } else {
      std::barrier sync{static_cast<std::ptrdiff_t>(kTestThreadNum + 1)};
      std::vector<std::thread> threads{};
      for (size_t t = 0; t < kTestThreadNum; ++t) {
        threads.emplace_back([&] {
          for (size_t i = 0; i < kRepeatNum; ++i) {
            for (size_t j = 0; j < kSmallOpsNum; ++j) MwCAS(targets);
            sync.arrive_and_wait();  // finish operations
            sync.arrive_and_wait();  // wait for GC to restart
          }
        });
      }
      for (size_t i = 0; i < kRepeatNum; ++i) {
        sync.arrive_and_wait();
        StopGC();
        VerifyRawFields(targets, (i + 1) * kTestThreadNum * kSmallOpsNum);
        StartGC();
        sync.arrive_and_wait();
      }
      for (auto&& t : threads) t.join();
    }
  }

  /**
   * @brief Verify that threads can take over the descriptors of exited ones.
   *
   */
  void
  VerifyTakeOver()
  {
    constexpr size_t kMaxThreadNum = 8;
    constexpr size_t kThreadNum = 64;
    const auto targets = GetFixedTargets();

    // reuse a few thread IDs repeatedly
    StopGC();
    dbgroup::thread::IDManager::SetMaxThreadNum(kMaxThreadNum);
    StartGC();
    for (size_t i = 0; i < kThreadNum; ++i) {
      std::thread{[&] {
        for (size_t j = 0; j < kSmallOpsNum; ++j) MwCAS(targets);
      }}.join();
    }
    StopGC();
    VerifyRawFields(targets, kThreadNum * kSmallOpsNum);
  }

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  static constexpr size_t kSmallOpsNum = 1000;

  /*##########################################################################*
   * Internal utility functions
   *##########################################################################*/

  static void
  StartGC()
  {
    if constexpr (!std::is_same_v<MwCASDesc, DLFMwCAS>) {
      MwCASDesc::StartGC();
    }
  }

  static void
  StopGC()
  {
    if constexpr (!std::is_same_v<MwCASDesc, DLFMwCAS>) {
      MwCASDesc::StopGC();
    }
  }

  static auto
  GetFixedTargets()  //
      -> MwCASTargets
  {
    MwCASTargets targets(kMwCASCapacity);
    std::iota(targets.begin(), targets.end(), 0);
    return targets;
  }

  /**
   * @brief Verify that target words have expected values without descriptors.
   *
   * @param targets The positions of target words.
   * @param expected An expected value.
   */
  void
  VerifyRawFields(  //
      const MwCASTargets& targets,
      const size_t expected)
  {
    for (const auto pos : targets) {
      EXPECT_EQ(target_fields_[pos] & kMwCASFlag, 0);
      EXPECT_EQ(ReadValue<Target>(&(target_fields_[pos])), expected);
    }
  }

  template <class T>
  static auto
  ReadValue(             //
      void* const addr)  //
      -> T
  {
    if constexpr (std::is_same_v<MwCASDesc, LFMwCASWeak>) {
      return MwCASDesc::template Read<T>(addr).first;
    } else {
      return MwCASDesc::template Read<T>(addr);
    }
  }

  /**
   * @brief Swap all the fields at once if they have an expected value.
   *
   * @retval true if a MwCAS operation succeeds.
   * @retval false otherwise.
   */
  template <class T>
  static auto
  Swap(  //
      std::array<T, kMwCASCapacity>& fields,
      const T old_val,
      const T new_val)  //
      -> bool
  {
    if constexpr (std::is_same_v<MwCASDesc, DLFMwCAS>) {
      MwCASDesc desc{};
      for (auto& field : fields) {
        desc.AddMwCASTarget(std::bit_cast<void*>(&field), old_val, new_val);
      }
      return desc.MwCAS();
    } else {
      [[maybe_unused]] const auto& guard = MwCASDesc::CreateEpochGuard();
      auto* const desc = MwCASDesc::GetDescriptor();
      for (auto& field : fields) {
        desc->AddMwCASTarget(std::bit_cast<void*>(&field), old_val, new_val);
      }
      return desc->MwCAS();
    }
  }

  void
  MwCAS(  //
      const MwCASTargets& targets)
  {
    if constexpr (std::is_same_v<MwCASDesc, DLFMwCAS>) {
      while (true) {
        MwCASDesc desc{};
        for (auto idx : targets) {
          auto* const addr = &(target_fields_[idx]);
          const auto cur_val = MwCASDesc::template Read<Target>(addr, kRelaxed);
          const auto new_val = cur_val + 1;
          desc.AddMwCASTarget(addr, cur_val, new_val, kRelaxed);
        }
        if (desc.MwCAS()) return;
      }
    } else if constexpr (std::is_same_v<MwCASDesc, LFMwCASWeak>) {
      while (true) {
        [[maybe_unused]] const auto& guard = MwCASDesc::CreateEpochGuard();
        auto* const desc = MwCASDesc::GetDescriptor();
        for (auto idx : targets) {
          auto* const addr = &(target_fields_[idx]);
          const auto [cur_val, word] = MwCASDesc::template Read<Target>(addr, kRelaxed);
          const auto new_val = cur_val + 1;
          desc->AddMwCASTarget(addr, word, new_val, kRelaxed);
        }
        if (desc->MwCAS()) return;
      }
    } else {
      while (true) {
        [[maybe_unused]] const auto& guard = MwCASDesc::CreateEpochGuard();
        auto* const desc = MwCASDesc::GetDescriptor();
        for (auto idx : targets) {
          auto* const addr = &(target_fields_[idx]);
          const auto cur_val = MwCASDesc::template Read<Target>(addr, kRelaxed);
          const auto new_val = cur_val + 1;
          desc->AddMwCASTarget(addr, cur_val, new_val, kRelaxed);
        }
        if (desc->MwCAS()) return;
      }
    }
  }

  void
  RunMwCAS(  //
      const size_t thread_num)
  {
    std::vector<std::thread> threads{};

    {  // create a lock to prevent workers from executing
      const std::unique_lock<std::shared_mutex> guard{worker_lock_};

      // run a function over multi-threads
      std::mt19937_64 rand_engine(kRandomSeed);  // NOLINT
      for (size_t i = 0; i < thread_num; ++i) {
        const auto rand_seed = rand_engine();
        threads.emplace_back(&MwCASDescriptorFixture::MwCASRandomly, this, rand_seed);
      }

      // wait for all workers to finish initialization
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const std::unique_lock<std::shared_mutex> lock{main_lock_};
    }

    // wait for all workers to finish
    for (auto&& t : threads) t.join();
  }

  void
  MwCASRandomly(  //
      const size_t rand_seed)
  {
    std::vector<MwCASTargets> operations{};
    operations.reserve(kOpsNum);

    {  // create a lock to prevent a main thread
      const std::shared_lock<std::shared_mutex> guard{main_lock_};

      // prepare operations to be executed
      std::mt19937_64 rand_engine{rand_seed};  // NOLINT
      for (size_t i = 0; i < kOpsNum; ++i) {
        // select MwCAS target fields randomly
        MwCASTargets targets{};
        targets.reserve(kMwCASCapacity);
        while (targets.size() < kMwCASCapacity) {
          const size_t idx = zipf_dist_(rand_engine);
          const auto iter = std::find(targets.begin(), targets.end(), idx);
          if (iter == targets.end()) {
            targets.emplace_back(idx);
          }
        }
        std::sort(targets.begin(), targets.end());

        // add a new targets
        operations.emplace_back(std::move(targets));
      }
    }

    {  // wait for a main thread to release a lock
      const std::shared_lock<std::shared_mutex> lock{worker_lock_};
      for (auto&& targets : operations) {
        MwCAS(targets);
      }
    }
  }

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  Target target_fields_[kTargetFieldNum]{};

  Zipf zipf_dist_{0, kTargetFieldNum - 1, kSkewParameter};

  std::shared_mutex main_lock_{};

  std::shared_mutex worker_lock_{};
};

/*############################################################################*
 * Preparation for typed testing
 *############################################################################*/

using MwCASDescriptors = ::testing::Types<DLFMwCAS, LFMwCAS, LFMwCASWeak, AOPT, CASN>;
TYPED_TEST_SUITE(MwCASDescriptorFixture, MwCASDescriptors);

/*############################################################################*
 * Unit test definitions
 *############################################################################*/

TYPED_TEST(  //
    MwCASDescriptorFixture,
    MwCASWithSingleThreadCorrectlyIncrementTargets)
{
  TestFixture::VerifyMwCAS(1);
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    MwCASWithMultiThreadsCorrectlyIncrementTargets)
{
  TestFixture::VerifyMwCAS(kTestThreadNum);
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    GCStopsAndRestartsWithLivingThreads)
{
  TestFixture::VerifyStopGC(false);
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    GCStopsWhileThreadsAreExiting)
{
  TestFixture::VerifyStopGC(true);
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    ThreadsTakeOverDescriptorsOfExitedOnes)
{
  TestFixture::VerifyTakeOver();
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    MwCASSwapsPointers)
{
  uint64_t old_obj{};
  uint64_t new_obj{};
  TestFixture::template VerifySwap<uint64_t*>(&old_obj, &new_obj);
}

TYPED_TEST(  //
    MwCASDescriptorFixture,
    MwCASSwapsUserDefinedClasses)
{
  MyClass old_val{};
  MyClass new_val{};
  old_val = 1UL;
  new_val = 2UL;
  TestFixture::template VerifySwap<MyClass>(old_val, new_val);
}

}  // namespace dbgroup::atomic::mwcas::test
