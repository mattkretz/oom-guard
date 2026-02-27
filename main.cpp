/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright © 2023 GSI Helmholtzzentrum fuer Schwerionenforschung GmbH
 *                  Matthias Kretz <m.kretz@gsi.de>
 */

#include <signal.h>
#include <sys/mman.h>
#include <sys/types.h>

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <experimental/simd>
#include <filesystem>
#include <fstream>
#include <memory_resource>
#include <new>
#include <optional>
#include <thread>
#include <string_view>

namespace stdx = std::experimental;
namespace fs = std::filesystem;

template <typename T, int N>
using simd = stdx::simd<T, stdx::simd_abi::deduce_t<T, N>>;

template <typename T, int N>
  constexpr simd<T, N> dec_digits([](auto i) {
              T r = 1;
              for (int j = N - 1 - i; j; --j)
                r *= 10;
              return r;
            });

/*template <typename T, typename Abi>
  void print(const stdx::simd<T, Abi>& v)
  {
    std::cout << '[' << v[0];
    for (int i = 1; i < v.size(); ++i)
      std::cout << ", " << v[i];
    std::cout << ']';
  }*/

std::array<std::byte, 2 * 1024 * 1024> s_buffer0;
std::array<std::byte, 512 * 1024> s_buffer1;
std::pmr::monotonic_buffer_resource s_outer_memory {s_buffer0.data(), s_buffer0.size()};
std::pmr::monotonic_buffer_resource s_inner_memory {s_buffer1.data(), s_buffer1.size()};

std::pmr::monotonic_buffer_resource* s_memory_ptr = &s_outer_memory;

void*
operator new(std::size_t n)
{
  void* ptr = s_memory_ptr->allocate(n);
  //std::fprintf(stderr, "new(%zd) -> %p\n", n, ptr);
  return ptr;
}

void
operator delete(void*) noexcept {}

void
operator delete[](void*) noexcept {}

void
operator delete(void*, std::size_t) noexcept {}

void
operator delete[](void*, std::size_t) noexcept {}

[[gnu::noipa]]
std::optional<unsigned>
string_to_uint(const char* s, const int size) noexcept
{
  assert(size <= 10); // 32-bit uint has max 10 digits
  if (size <= 0)
    return 0;

  alignas(16) char name[13] = "000000000000";
  std::memcpy(name + 12 - size, s, size);
  simd<char, 8> c0(name, stdx::overaligned<16>);
  simd<char, 4> c1(name + 8, stdx::overaligned<8>);
  where(c0 == ' ', c0) = '0';
  where(c1 == ' ', c1) = '0';
  if (any_of(c0 < '0' or c0 > '9') or any_of(c1 < '0' or c1 > '9'))
    return std::nullopt;

  return reduce(stdx::static_simd_cast<simd<unsigned short, 4>>(c1 - '0')
                  * dec_digits<unsigned short, 4>)
           + reduce(stdx::static_simd_cast<simd<unsigned short, 8>>(c0 - '0')
                      * dec_digits<unsigned short, 8>) * 10000u;
}

class inner_memory_scope
{
public:
  inner_memory_scope()
  {
    s_inner_memory.release();
    s_memory_ptr = &s_inner_memory;
  }

  ~inner_memory_scope()
  { s_memory_ptr = &s_outer_memory; }
};

template <int N>
  int
  string_to_int(std::string_view s)
  {
    assert(s.size() == N + 3);
    simd<char, N> characters(s.data(), stdx::overaligned<16>);
    const auto digits = stdx::simd_cast<simd<int, N>>(characters - '0');
    return reduce(digits * dec_digits<int, N>);
  }

int
main()
{
  std::printf("oom-guard 0.4\n"
              "Copyright © 2023-2026 GSI Helmholtzzentrum fuer Schwerionenforschung GmbH\n"
              "License GPLv3+: GNU GPL version 3 or later <https://gnu.org/licenses/gpl.html>.\n"
              "This is free software: you are free to change and redistribute it.\n"
              "There is NO WARRANTY, to the extent permitted by law.\n\n"
              "Written by Matthias Kretz.\n");
  {
    int status = mlock(s_buffer0.data(), s_buffer0.size());
    status += mlock(s_buffer1.data(), s_buffer1.size());
    status += mlockall(MCL_CURRENT);
    if (status != 0)
      std::perror("mlock");
  }
  for (;;)
    {
      s_outer_memory.release();

      using namespace std::chrono_literals;
      auto sleep_time = 1000ms;

      std::ifstream meminfo("/proc/meminfo");
      alignas(16) char buf[128] = {};
      do { meminfo >> buf; } while (std::string_view(buf) != "MemAvailable:");
      meminfo >> buf;
      const std::string_view avail_in_kb(buf);
      int avail = 0; // in MB (truncated)
      switch (avail_in_kb.size())
      {
        case 10: avail = string_to_int<7>(avail_in_kb); break;
        case 9: avail = string_to_int<6>(avail_in_kb); break;
        case 8: avail = string_to_int<5>(avail_in_kb); break;
        case 7: avail = string_to_int<4>(avail_in_kb); break;
        case 6: avail = string_to_int<3>(avail_in_kb); break;
        case 5: avail = string_to_int<2>(avail_in_kb); break;
        case 4: avail = string_to_int<1>(avail_in_kb); break;
      }

      if (avail < 4000)
        {
          const fs::path proc("/proc");
          int max = 0;
          char cmdline_path[128];
          for(const auto& dir : fs::directory_iterator(proc))
            {
              inner_memory_scope _;
              if (not dir.is_directory())
                continue;
              const fs::directory_entry cmdline_ent(dir.path() / "cmdline");
              if (not cmdline_ent.exists())
                continue;
              char cmdline[256];
              std::ifstream file(cmdline_ent.path());
              file >> cmdline;
              if (nullptr == std::strstr(cmdline, "cc1plus"))
                continue;
              // kill unconditionally
              const std::string& filename = dir.path().filename().string();
              if (filename.size() > 10)
                continue;
              const auto pid_value = string_to_uint(filename.c_str(), filename.size());
              if (not pid_value)
                continue;
              const pid_t pid = pid_value.value();
              //kill(pid, SIGKILL);
              std::printf("Terminating PID %d: %s\n", pid, cmdline);
              break;
            }

          // reduce sleep time, a process might be in the process of allocating the remaining memory
          sleep_time = 5ms;
        }
      //else
        //std::printf("All good: %d MiB available\n", avail);

      std::this_thread::sleep_for(sleep_time);
    }
}
