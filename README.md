# MwCAS

[![Ubuntu 26.04](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_26.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_26.yaml?query=branch%3Amain) [![Ubuntu 24.04](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_24.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_24.yaml?query=branch%3Amain) [![Ubuntu 22.04](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_22.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_22.yaml?query=branch%3Amain) [![macOS](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/mac.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/mac.yaml?query=branch%3Amain)

This repository is an open source implementation of a multi-word compare-and-swap (MwCAS) operation for research use. This implementation is based on Harris et al.'s CASN operation[^1] with some optimizations. For more information, please refer to the following paper.

> K. Sugiura and Y. Ishikawa, "Implementation of a Multi-Word Compare-and-Swap Operation without Garbage Collection," IEICE Transactions on Information and Systems, Vol. E105-D, No.5, pp. 946-954, May 2022. (DOI: [10.1587/transinf.2021DAP0011](https://doi.org/10.1587/transinf.2021DAP0011))

- [Build](#build)
    - [Prerequisites](#prerequisites)
    - [Build Options](#build-options)
    - [Build and Run Unit Tests](#build-and-run-unit-tests)
- [Usage](#usage)
    - [Linking by CMake](#linking-by-cmake)
    - [MwCAS Implementations](#mwcas-implementations)
    - [MwCAS APIs](#mwcas-apis)
    - [Lock-Free MwCAS](#lock-free-mwcas)
    - [Swapping Your Own Classes with MwCAS](#swapping-your-own-classes-with-mwcas)
- [Acknowledgments](#acknowledgments)

## Build

### Prerequisites

```bash
sudo apt update && sudo apt install -y \
  build-essential \
  cmake
```

CMake fetches the other dependencies during the configuration: [cpp-utility](https://github.com/dbgroup-nagoya-u/cpp-utility), [memory-manager](https://github.com/dbgroup-nagoya-u/memory-manager), and [GoogleTest](https://github.com/google/googletest) for unit tests.

### Build Options

#### Tuning Parameters

- `MWCAS_CAPACITY`: The maximum number of target words of MwCAS (default: `4`).
    - In order to maximize performance, it is desirable to specify the minimum number needed. Otherwise, the extra space will pollute the CPU cache.
- `MWCAS_VALUE_BIT_NUM`: The maximum number of bits for representing values (default: `48`). This parameter is used only in `dbgroup::atomic::mwcas::lock_free::MwCASDescriptorWeak`, which uses the remaining bits for versions.
- `MWCAS_RETRY_THRESHOLD`: The maximum number of retries for preventing busy loops. (default: `10`).
- `MWCAS_BACKOFF_TIME`: A back-off time for preventing busy loops [us]. (default: `10`).
- `MWCAS_USE_BACKOFF`: Use exponential back-off before helping other MwCAS operations if `ON` (default: `ON`). This parameter is used only in the lock-free implementations.

#### Parameters for Unit Testing

- `MWCAS_BUILD_TESTS`: build unit tests if `ON` (default: `OFF`).
- `DBGROUP_TEST_THREAD_NUM`: The number of threads to run unit tests (default `2`).
- `DBGROUP_TEST_RANDOM_SEED`: A fixed seed value to reproduce the results of unit tests (default `0`).
- `MWCAS_TEST_SANITIZER`: Sanitizers for unit tests and their dependencies (default `none`).
    - `thread`: use ThreadSanitizer. We recommend Clang 18 or later.
    - `address`: use AddressSanitizer and UndefinedBehaviorSanitizer.

### Build and Run Unit Tests

```bash
cmake -S . -B build/release \
  -DCMAKE_BUILD_TYPE=Release \
  -DMWCAS_BUILD_TESTS=ON
cmake --build build/release --parallel
ctest --test-dir build/release
```

## Usage

### Linking by CMake

Add this library to your build in `CMakeLists.txt`.

```cmake
FetchContent_Declare(
  mwcas
  GIT_REPOSITORY "https://github.com/dbgroup-nagoya-u/mwcas.git"
  GIT_TAG "<commit_tag_you_want_to_use>"
)
FetchContent_MakeAvailable(mwcas)

add_executable(
  <target_bin_name>
  [<source> ...]
)
target_link_libraries(<target_bin_name> PRIVATE
  dbgroup::mwcas
)
```

### MwCAS Implementations

This library provides the following descriptors in the `dbgroup::atomic::mwcas` namespace.

| Descriptor | Header (in `dbgroup/atomic/mwcas/`) | Description |
| :-- | :-- | :-- |
| `deadlock_free::MwCASDescriptor` | `deadlock_free/mwcas_descriptor.hpp` | Waits for other MwCAS operations. This does not require garbage collection. |
| `lock_free::MwCASDescriptor` | `lock_free/mwcas_descriptor.hpp` | Helps other MwCAS operations. |
| `lock_free::MwCASDescriptorWeak` | `lock_free/mwcas_descriptor_weak.hpp` | Helps other MwCAS operations and embeds versions in target words. |
| `lock_free::AOPTDescriptor` | `lock_free/aopt_descriptor.hpp` | An implementation of the AOPT algorithm. |
| `lock_free::CASNDescriptor` | `lock_free/casn_descriptor.hpp` | An implementation of the CASN algorithm[^1]. |

### MwCAS APIs

The following code shows the basic usage of this library. Note that you need to use a `MwCASDescriptor::Read` API to read a current value from a MwCAS target address. Otherwise, you may read an inconsistent data (e.g., an embedded MwCAS descriptor).

```cpp
#include <iostream>
#include <thread>
#include <vector>

#include "dbgroup/atomic/mwcas/deadlock_free/mwcas_descriptor.hpp"

// use four threads for a multi-threading example
constexpr size_t kThreadNum = 4;

// the number of MwCAS operations in each thread
constexpr size_t kExecNum = 1e6;

// use an unsigned long type as MwCAS targets
using Target = uint64_t;

// aliases for simplicity
using dbgroup::atomic::mwcas::deadlock_free::MwCASDescriptor;

int
main([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
{
  // targets of a 2wCAS example
  Target word_1 = 0;
  Target word_2 = 0;

  // a lambda function for multi-threading
  auto f = [&]() {
    for (size_t i = 0; i < kExecNum; ++i) {
      // continue until a MwCAS operation succeeds
      while (true) {
        // create a MwCAS descriptor
        MwCASDescriptor desc{};

        // prepare expected values
        const auto old_1 = MwCASDescriptor::Read<Target>(&word_1);
        const auto old_2 = MwCASDescriptor::Read<Target>(&word_2);

        // register MwCAS targets with the descriptor
        desc.AddMwCASTarget(&word_1, old_1, old_1 + 1);
        desc.AddMwCASTarget(&word_2, old_2, old_2 + 1);

        // try MwCAS
        if (desc.MwCAS()) break;
      }
    }
  };

  // perform MwCAS operations with multi-threads
  std::vector<std::thread> threads{};
  for (size_t i = 0; i < kThreadNum; ++i) threads.emplace_back(f);
  for (auto&& thread : threads) thread.join();

  // check whether MwCAS operations are performed consistently
  std::cout << "1st field: " << word_1 << std::endl  //
            << "2nd field: " << word_2 << std::endl;

  return 0;
}
```

This code will output the following results.

```txt
1st field: 4000000
2nd field: 4000000
```

### Lock-Free MwCAS

The lock-free implementations manage their descriptors with epoch-based garbage collection, so their usage differs from that of the deadlock-free one as follows.

- Call `StartGC` before performing MwCAS operations and `StopGC` after all the threads finish their operations. The threads do not have to exit before `StopGC`.
    - Release target words after `StopGC`. In particular, `AOPTDescriptor` may leave descriptors in target words even after MwCAS operations finish, and `StopGC` writes final values back to the words.
    - The maximum number of threads is fixed when `StartGC` is called. If you change it with `dbgroup::thread::IDManager::SetMaxThreadNum`, do so in advance.
- Keep an epoch guard created by `CreateEpochGuard` while reading targets and performing a MwCAS operation.
- Get a descriptor with `GetDescriptor` instead of constructing it. The `MwCAS` function takes the ownership of the descriptor, so do not reuse or delete it after the call.

```cpp
#include <iostream>
#include <thread>
#include <vector>

#include "dbgroup/atomic/mwcas/lock_free/mwcas_descriptor.hpp"

constexpr size_t kThreadNum = 4;
constexpr size_t kExecNum = 1e6;

using Target = uint64_t;
using dbgroup::atomic::mwcas::lock_free::MwCASDescriptor;

int
main([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
{
  Target word_1 = 0;
  Target word_2 = 0;

  auto f = [&]() {
    for (size_t i = 0; i < kExecNum; ++i) {
      while (true) {
        // prevent descriptors from being released
        [[maybe_unused]] const auto guard = MwCASDescriptor::CreateEpochGuard();

        // get a descriptor managed by garbage collection
        auto* const desc = MwCASDescriptor::GetDescriptor();

        const auto old_1 = MwCASDescriptor::Read<Target>(&word_1);
        const auto old_2 = MwCASDescriptor::Read<Target>(&word_2);
        desc->AddMwCASTarget(&word_1, old_1, old_1 + 1);
        desc->AddMwCASTarget(&word_2, old_2, old_2 + 1);
        if (desc->MwCAS()) break;
      }
    }
  };

  // start garbage collection before performing MwCAS operations
  MwCASDescriptor::StartGC();

  std::vector<std::thread> threads{};
  for (size_t i = 0; i < kThreadNum; ++i) threads.emplace_back(f);
  for (auto&& thread : threads) thread.join();

  // stop garbage collection after all the operations finish
  MwCASDescriptor::StopGC();

  std::cout << "1st field: " << word_1 << std::endl  //
            << "2nd field: " << word_2 << std::endl;

  return 0;
}
```

Note that `MwCASDescriptorWeak::Read` returns a pair of a value and an actual word with its version. Use the word as an expected value.

```cpp
const auto [value, word] = MwCASDescriptorWeak::Read<Target>(&target);
desc->AddMwCASTarget(&target, word, value + 1);
```

In this case, target words contain versions even after MwCAS operations finish, so always read them via the `Read` function.

### Swapping Your Own Classes with MwCAS

By default, this library only deals with `unsigned long` and pointer types as MwCAS targets. To make your own class the target of MwCAS operations, it must satisfy the following conditions:

1. the byte length of the class is `8` (i.e., `static_assert(sizeof(<your_class>) == 8)`),
2. at least the most significant bit is reserved for MwCAS and initialized by zeros (`CASNDescriptor` reserves the two most significant bits, and `MwCASDescriptorWeak` reserves all the bits other than the lower `MWCAS_VALUE_BIT_NUM` ones),
3. the class satisfies [the conditions of the std::atomic template](https://en.cppreference.com/w/cpp/atomic/atomic#Primary_template), and
4. a specialized `CanMwCAS` function is implemented in `dbgroup::atomic::mwcas` namespace and returns `true`.

The following snippet is an example implementation of a class that can be processed by MwCAS operations.

```cpp
struct MyClass {
  /// an actual data
  uint64_t data : 63;

  /// reserve at least one bit for MwCAS operations
  uint64_t control_bits : 1;

  // control bits must be initialized by zeros
  constexpr MyClass() : data{}, control_bits{0} {
    // ... some initializations ...
  }

  // target class must satisfy conditions of the std::atomic template
  ~MyClass() = default;
  constexpr MyClass(const MyClass &) = default;
  constexpr MyClass &operator=(const MyClass &) = default;
  constexpr MyClass(MyClass &&) = default;
  constexpr MyClass &operator=(MyClass &&) = default;
};

namespace dbgroup::atomic::mwcas
{
/**
 * @brief Specialization to enable MwCAS to swap our sample class.
 *
 */
template <>
constexpr bool
CanMwCAS<MyClass>()
{
  return true;
}

}  // namespace dbgroup::atomic::mwcas
```

## Acknowledgments

This work is based on results from project JPNP16007 commissioned by the New Energy and Industrial Technology Development Organization (NEDO), and it was supported partially by KAKENHI (JP16H01722, JP20K19804, JP21H03555, JP22H03594, and JP25K21206).

We used Claude, a generative AI model developed by Anthropic, to assist with development tasks such as debugging.

[^1]: T. L. Harris, K. Fraser, and I. A. Pratt, "A practical multi-word compare-and-swap operation," In Proc. DISC, pp. 265-279, 2002.
