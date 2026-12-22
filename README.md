# MwCAS

[![Ubuntu 24.04](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_24.yaml/badge.svg)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_24.yaml) [![Ubuntu 22.04](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_22.yaml/badge.svg)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/ubuntu_22.yaml) [![macOS](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/mac.yaml/badge.svg)](https://github.com/dbgroup-nagoya-u/mwcas/actions/workflows/mac.yaml)

This repository is an open source implementation of a multi-word compare-and-swap (MwCAS) operation for research use. This implementation is based on Harris et al.'s CASN operation[^1] with some optimizations. For more information, please refer to the following paper.

> K. Sugiura and Y. Ishikawa, "Implementation of a Multi-Word Compare-and-Swap Operation without Garbage Collection," IEICE Transactions on Information and Systems, Vol. E105-D, No.5, pp. 946-954, May 2022. (DOI: [10.1587/transinf.2021DAP0011](https://doi.org/10.1587/transinf.2021DAP0011))

## Build

**Note**: this is a header only library. You can use this without pre-build.

### Prerequisites

```bash
sudo apt update && sudo apt install -y build-essential cmake
cd <your_workspace_dir>
git clone https://github.com/dbgroup-nagoya-u/mwcas.git
cd mwcas
```

### Build Options

#### Tuning Parameters

- `MWCAS_CAPACITY`: The maximum number of target words of MwCAS (default: `4`).
    - In order to maximize performance, it is desirable to specify the minimum number needed. Otherwise, the extra space will pollute the CPU cache.
- `MWCAS_VALUE_BIT_NUM`: The maximum number of bits for representing values (default: `48`). This parameter is used only in `dbgroup::atomic::mwcas::lock_free::MwCASDescriptor`.
- `MWCAS_RETRY_THRESHOLD`: The maximum number of retries for preventing busy loops. (default: `10`).
- `MWCAS_BACKOFF_TIME`: A back-off time for preventing busy loops [us]. (default: `10`).

#### Parameters for Unit Testing

- `MWCAS_BUILD_TESTS`: build unit tests if `ON` (default: `OFF`).
- `DBGROUP_TEST_THREAD_NUM`: The number of threads to run unit tests (default `2`).
- `DBGROUP_TEST_RANDOM_SEED`: A fixed seed value to reproduce the results of unit tests (default `0`).
- `MWCAS_TEST_SANITIZER`: Sanitizers for unit tests and their dependencies (default `none`).
    - `thread`: use ThreadSanitizer. We recommend Clang 18 or later.
    - `address`: use AddressSanitizer and UndefinedBehaviorSanitizer.

### Build and Run Unit Tests

```bash
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release -DMWCAS_BUILD_TESTS=ON ..
make -j
ctest -C Release
```

## Usage

### Linking by CMake

1. Download the files in any way you prefer (e.g., `git submodule`).

    ```bash
    cd <your_project_workspace>
    mkdir external
    git submodule add https://github.com/dbgroup-nagoya-u/mwcas.git external/mwcas
    ```

1. Add this library to your build in `CMakeLists.txt`.

    ```cmake
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/mwcas")

    add_executable(
      <target_bin_name>
      [<source> ...]
    )
    target_link_libraries(<target_bin_name> PRIVATE
      dbgroup::mwcas
    )
    ```

### MwCAS APIs

The following code shows the basic usage of this library. Note that you need to use a `MwCASDescriptor::Read` API to read a current value from a MwCAS target address. Otherwise, you may read an inconsistent data (e.g., an embedded MwCAS descriptor).

```cpp
#include <iostream>
#include <thread>
#include <vector>

#include "dbgroup/atomic/mwcas/deadlock_free/mwcas_descriptor.hpp"
// #include "dbgroup/atomic/mwcas/lock_free/mwcas_descriptor.hpp"

// use four threads for a multi-threading example
constexpr size_t kThreadNum = 4;

// the number of MwCAS operations in each thread
constexpr size_t kExecNum = 1e6;

// use an unsigned long type as MwCAS targets
using Target = uint64_t;

// aliases for simplicity
using dbgroup::atomic::mwcas::deadlock_free::MwCASDescriptor;
// using dbgroup::atomic::mwcas::lock_free::MwCASDescriptor;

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

### Swapping Your Own Classes with MwCAS

By default, this library only deal with `unsigned long` and pointer types as MwCAS targets. To make your own class the target of MwCAS operations, it must satisfy the following conditions:

1. the byte length of the class is `8` (i.e., `static_assert(sizeof(<your_class>) == 8)`),
2. at least the last one bit is reserved for MwCAS and initialized by zeros,
3. the class satisfies [the conditions of the std::atomic template](https://en.cppreference.com/w/cpp/atomic/atomic#Primary_template), and
4. a specialized `CanMwCAS` function is implemented in `dbgroup::atomic::mwcas` namespace and returns `true`.

The following snippet is an example implementation of a class that can be processed by MwCAS operations.

```cpp
struct MyClass {
  /// an actual data
  uint64_t data : 63;

  /// reserve at least one bit for MwCAS operations
  uint64_t control_bits : 1;

  // control bits must be initialzed by zeros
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

This work is based on results obtained from project JPNP16007 commissioned by the New Energy and Industrial Technology Development Organization (NEDO). In addition, this work was supported partly by KAKENHI (16H01722 and 20K19804).

[^1]: T. L. Harris, K. Fraser, and I. A. Pratt, "A practical multi-word compare-and-swap operation,” In Proc. DISC, pp. 265-279, 2002.
