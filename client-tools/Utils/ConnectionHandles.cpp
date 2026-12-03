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

#include "ConnectionHandles.h"

#include <utility>

namespace arangodb {

auto ConnectionHandles::connection() const
    -> std::shared_ptr<fuerte::Connection> const& {
  return _active.connection;
}

auto ConnectionHandles::config() -> ConnectionConfig& { return _active.config; }

auto ConnectionHandles::config() const -> ConnectionConfig const& {
  return _active.config;
}

auto ConnectionHandles::activeHandle() const -> std::string const& {
  return _activeHandle;
}

auto ConnectionHandles::inactive() const
    -> std::unordered_map<std::string, Entry> const& {
  return _inactive;
}

void ConnectionHandles::keep(std::string const& handle, Entry entry) {
  if (entry.connection == nullptr) {
    return;
  }
  if (handle.empty() ||
      entry.connection->state() == fuerte::Connection::State::Closed) {
    entry.connection->cancel();
    return;
  }
  auto it = _inactive.find(handle);
  if (it == _inactive.end()) {
    _inactive.emplace(handle, std::move(entry));
    return;
  }
  // a later connection for the handle replaces the earlier one
  if (it->second.connection != entry.connection) {
    it->second.connection->cancel();
  }
  it->second = std::move(entry);
}

auto ConnectionHandles::take(std::string const& handle)
    -> std::optional<Entry> {
  auto it = _inactive.find(handle);
  if (it == _inactive.end()) {
    return std::nullopt;
  }
  auto entry = std::move(it->second);
  _inactive.erase(it);
  return entry;
}

void ConnectionHandles::activate(std::string const& handle, Entry entry) {
  if (auto kept = take(handle);
      kept.has_value() && kept->connection != entry.connection) {
    kept->connection->cancel();
  }
  if (_active.connection != nullptr && _active.connection != entry.connection) {
    if (_activeHandle == handle) {
      _active.connection->cancel();
    } else {
      deactivate();
    }
  }
  _active = std::move(entry);
  _activeHandle = handle;
}

void ConnectionHandles::deactivate() {
  keep(_activeHandle, Entry{std::move(_active.connection), _active.config});
  _active.connection.reset();
  _activeHandle.clear();
}

void ConnectionHandles::dropActive() {
  if (_active.connection != nullptr) {
    _active.connection->cancel();
  }
  _active.connection.reset();
  _activeHandle.clear();
}

void ConnectionHandles::clear() {
  for (auto const& [handle, entry] : _inactive) {
    entry.connection->cancel();
  }
  _inactive.clear();
  dropActive();
}

}  // namespace arangodb
