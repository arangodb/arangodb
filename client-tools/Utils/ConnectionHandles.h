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

#include "Utils/ConnectionConfig.h"

#include <fuerte/connection.h>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace arangodb {

/**
 * The connections of a client, at most one per handle
 *
 * A handle identifies a connection configuration, such as endpoint and user.
 * One connection is active; the others are kept for reuse when the client
 * switches back to their handle. A later connection for a handle replaces an
 * earlier one. Closed connections are not kept. Every connection that is
 * replaced or forgotten is cancelled, rather than left open until its last
 * user releases it.
 *
 * Each connection is kept with the ConnectionConfig it was created with. The
 * config of the active entry also serves as the configuration to connect with
 * next while no connection is active, so it outlives deactivate().
 *
 * Not thread-safe.
 *
 * Example:
 *   ConnectionHandles handles;
 *   handles.activate("a", {connectionA, configA});
 *   handles.activate("b", {connectionB, configB});  // keeps "a"
 *   auto a = handles.take("a");  // "a" is no longer kept
 */
class ConnectionHandles {
 public:
  struct Entry {
    std::shared_ptr<fuerte::Connection> connection;
    ConnectionConfig config;
  };

  /// the active connection; null if none, and possibly closed
  auto connection() const -> std::shared_ptr<fuerte::Connection> const&;

  /// the configuration of the active connection, or the one to connect with
  /// next while there is none
  auto config() -> ConnectionConfig&;
  auto config() const -> ConnectionConfig const&;

  /// the handle of the active connection; empty if there is none
  auto activeHandle() const -> std::string const&;

  /// the kept, inactive connections by handle
  auto inactive() const -> std::unordered_map<std::string, Entry> const&;

  /**
   * Keeps an inactive connection for reuse
   *
   * Null connections are ignored. Closed connections and connections without
   * a handle are not kept, but cancelled.
   */
  void keep(std::string const& handle, Entry entry);

  /**
   * Removes the kept connection of the handle and returns it
   */
  auto take(std::string const& handle) -> std::optional<Entry>;

  /**
   * Makes entry the active connection
   *
   * entry supersedes a kept connection of the same handle. The previously
   * active connection is kept, unless it has the same handle: then entry
   * supersedes it too.
   */
  void activate(std::string const& handle, Entry entry);

  /**
   * Keeps the active connection as an inactive one
   *
   * Afterwards no connection is active, but config() is unchanged.
   */
  void deactivate();

  /**
   * Cancels the active connection without keeping it
   */
  void dropActive();

  /**
   * Cancels all connections; config() is unchanged
   */
  void clear();

 private:
  Entry _active;
  std::string _activeHandle;
  std::unordered_map<std::string, Entry> _inactive;
};

}  // namespace arangodb
