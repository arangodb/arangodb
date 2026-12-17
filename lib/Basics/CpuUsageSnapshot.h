////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
///
////////////////////////////////////////////////////////////////////////////////

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace arangodb {

/// @brief simple struct to store a single CPU usage snapshot.
/// there are different slots for user time, nice time, system time, etc.
/// all values are supposed to be measured in units of USER_HZ
/// (1/100ths of a second on most architectures, use sysconf(_SC_CLK_TCK)
/// to obtain the right value), at least that is the unit that /proc
/// will report for them.
struct CpuUsageSnapshot {
  /// @brief create a CpuUsageSnapshot from the contents of /proc/stat
  /// expects an input buffer with 10 numbers, each seperated by a space
  /// characters
  static CpuUsageSnapshot fromString(char const* buffer,
                                     std::size_t bufferSize) noexcept;

  /// @brief subtract the values of another CpuUsageSnapshot from ourselves
  void subtract(CpuUsageSnapshot const& other) noexcept;

  /// @brief whether or not the snapshot contains valid data.
  /// this is false for empty snapshots
  bool valid() const noexcept;

  /// @brief clear/invalidate a snapshot
  void clear() noexcept;

  /// @brief return total CPU time spent in the snapshot, including idle time
  uint64_t total() const noexcept;

  /// @brief percent of user time (plus nice time) in ratio to total CPU time
  double userPercent() const noexcept {
    uint64_t t = total();
    return (t > 0) ? (100.0 * double(user + nice) / double(t)) : 0.0;
  }

  /// @brief percent of system time in ratio to total CPU time
  double systemPercent() const noexcept {
    uint64_t t = total();
    return (t > 0) ? (100.0 * double(system) / double(t)) : 0.0;
  }

  /// @brief percent of idle time in ratio to total CPU time
  double idlePercent() const noexcept {
    uint64_t t = total();
    return (t > 0) ? (100.0 * double(idle) / double(t)) : 0.0;
  }

  /// @brief percent of io wait time in ratio to total CPU time
  double iowaitPercent() const noexcept {
    uint64_t t = total();
    return (t > 0) ? (100.0 * double(iowait) / double(t)) : 0.0;
  }

  /// @brief percent of user time spent by the arangod process itself in ratio
  /// to total CPU time of the system. 100 means that the process has used all
  /// CPUs of the system exclusively in user mode.
  double processUserPercent() const noexcept {
    uint64_t t = total();
    // the process and system counters are not read atomically, so make sure we
    // never report more than 100%
    return (t > 0) ? std::min(100.0, 100.0 * double(processUser) / double(t))
                   : 0.0;
  }

  /// @brief percent of system time spent by the arangod process itself in ratio
  /// to total CPU time of the system.
  double processSystemPercent() const noexcept {
    uint64_t t = total();
    return (t > 0) ? std::min(100.0, 100.0 * double(processSystem) / double(t))
                   : 0.0;
  }

  /// @brief from `man proc`:
  ///  The amount of time, measured in units of USER_HZ (1/100ths of a second on
  ///  most architectures, use sysconf(_SC_CLK_TCK) to obtain the  right value),
  ///  that  the system ("cpu" line) or the specific CPU ("cpuN" line) spent in
  ///  various states:
  ///    user       (1) Time spent in user mode.
  ///    nice       (2) Time spent in user mode with low priority (nice).
  ///    system     (3) Time spent in system mode.
  ///    idle       (4) Time spent in the idle task.  This value should be
  ///    USER_HZ times the second entry in the /proc/uptime pseudo-file. iowait
  ///    (5) Time waiting for I/O to complete.  This value is not reliable, for
  ///    the following reasons: irq        (6) Time servicing interrupts.
  ///    softirq    (7) Time servicing softirqs.
  ///    steal      (8) Stolen time, which is the time spent in other operating
  ///    systems when running in a virtualized environment guest      (9) Time
  ///    spent running a virtual CPU for guest operating systems under the
  ///    control of the Linux kernel. guest_nice (10) Time spent running a niced
  ///    guest (virtual CPU for guest operating systems under the control of the
  ///    Linux kernel).
  ///  One Windows, only user, system and idle are used, where "system" is the
  ///  time spent in kernel mode.
  uint64_t user = 0;
  uint64_t nice = 0;
  uint64_t system = 0;
  uint64_t idle = 0;
  uint64_t iowait = 0;
  uint64_t irq = 0;
  uint64_t softirq = 0;
  uint64_t steal = 0;
  uint64_t guest = 0;
  uint64_t guestnice = 0;

  /// @brief user time (including nice time) spent by the arangod process
  /// itself, in the same unit as the system-wide values above. This does not
  /// come from /proc/stat, so it is not set by fromString(). It is already
  /// contained in user and nice, and thus must not be counted in total().
  uint64_t processUser = 0;

  /// @brief system time spent by the arangod process itself. Like processUser,
  /// this is not set by fromString() and must not be counted in total().
  uint64_t processSystem = 0;
};

}  // namespace arangodb
