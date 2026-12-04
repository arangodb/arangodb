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

#include "gtest/gtest.h"

#include "Utils/ConnectionConfig.h"
#include "Utils/ConnectionHandles.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

using namespace arangodb;

namespace {

/**
 * Connection that only has a state and counts how often it was cancelled
 */
class FakeConnection final : public fuerte::Connection {
 public:
  explicit FakeConnection(State state = State::Connected)
      : fuerte::Connection(fuerte::detail::ConnectionConfiguration{}),
        _state(state) {}

  void sendRequest(std::unique_ptr<fuerte::Request>,
                   fuerte::RequestCallback) override {}
  auto requestsLeft() const -> std::size_t override { return 0; }
  auto state() const -> State override { return _state; }
  void cancel() override {
    _state = State::Closed;
    ++cancelled;
  }
  auto localEndpoint() -> std::string override { return ""; }

  int cancelled = 0;

 private:
  State _state;
};

/**
 * Configuration told apart by its endpoint
 */
auto configAt(std::string const& endpoint) -> ConnectionConfig {
  ConnectionConfig config;
  config.settings.endpoint = endpoint;
  return config;
}

auto connected() -> std::shared_ptr<FakeConnection> {
  return std::make_shared<FakeConnection>();
}

auto closed() -> std::shared_ptr<FakeConnection> {
  return std::make_shared<FakeConnection>(FakeConnection::State::Closed);
}

}  // namespace

// keep

TEST(ConnectionHandlesTest, keepIgnoresNullConnection) {
  ConnectionHandles handles;

  handles.keep("a", {nullptr, configAt("tcp://a:1")});

  EXPECT_TRUE(handles.inactive().empty());
}

TEST(ConnectionHandlesTest, keepCancelsInsteadOfKeepingClosedConnection) {
  ConnectionHandles handles;
  auto const connection = closed();

  handles.keep("a", {connection, configAt("tcp://a:1")});

  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ(1, connection->cancelled);
}

TEST(ConnectionHandlesTest,
     keepCancelsInsteadOfKeepingConnectionWithoutHandle) {
  ConnectionHandles handles;
  auto const connection = connected();

  handles.keep("", {connection, configAt("tcp://c:1")});

  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ(1, connection->cancelled);
}

TEST(ConnectionHandlesTest, keepReplacesAndCancelsEarlierConnectionOfHandle) {
  ConnectionHandles handles;
  auto const earlier = connected();
  auto const later = connected();

  handles.keep("a", {earlier, configAt("tcp://earlier:1")});
  handles.keep("a", {later, configAt("tcp://later:1")});

  ASSERT_EQ(1u, handles.inactive().size());
  EXPECT_EQ(later, handles.inactive().at("a").connection);
  EXPECT_EQ("tcp://later:1",
            handles.inactive().at("a").config.settings.endpoint);
  EXPECT_EQ(1, earlier->cancelled);
  EXPECT_EQ(0, later->cancelled);
}

TEST(ConnectionHandlesTest, keepingTheSameConnectionAgainDoesNotCancelIt) {
  ConnectionHandles handles;
  auto const connection = connected();

  handles.keep("a", {connection, configAt("tcp://a:1")});
  handles.keep("a", {connection, configAt("tcp://a:1")});

  EXPECT_EQ(1u, handles.inactive().size());
  EXPECT_EQ(0, connection->cancelled);
}

// take

TEST(ConnectionHandlesTest, takeReturnsAndRemovesTheKeptEntry) {
  ConnectionHandles handles;
  auto const connection = connected();
  handles.keep("a", {connection, configAt("tcp://a:1")});

  auto const entry = handles.take("a");

  ASSERT_TRUE(entry.has_value());
  EXPECT_EQ(connection, entry->connection);
  EXPECT_EQ("tcp://a:1", entry->config.settings.endpoint);
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_FALSE(handles.take("a").has_value());
}

TEST(ConnectionHandlesTest, takeOfUnknownHandleIsEmpty) {
  ConnectionHandles handles;

  EXPECT_FALSE(handles.take("unknown").has_value());
}

// activate

TEST(ConnectionHandlesTest, activateMakesTheEntryActive) {
  ConnectionHandles handles;
  auto const connection = connected();

  handles.activate("a", {connection, configAt("tcp://a:1")});

  EXPECT_EQ(connection, handles.connection());
  EXPECT_EQ("tcp://a:1", handles.config().settings.endpoint);
  EXPECT_EQ("a", handles.activeHandle());
  EXPECT_TRUE(handles.inactive().empty());
}

TEST(ConnectionHandlesTest, activateKeepsThePreviouslyActiveConnection) {
  ConnectionHandles handles;
  auto const a = connected();
  auto const b = connected();
  handles.activate("a", {a, configAt("tcp://a:1")});

  handles.activate("b", {b, configAt("tcp://b:1")});

  EXPECT_EQ("b", handles.activeHandle());
  ASSERT_EQ(1u, handles.inactive().size());
  EXPECT_EQ(a, handles.inactive().at("a").connection);
  EXPECT_EQ("tcp://a:1", handles.inactive().at("a").config.settings.endpoint);
  EXPECT_EQ(0, a->cancelled);
}

TEST(ConnectionHandlesTest, activateSupersedesTheActiveConnectionOfTheHandle) {
  ConnectionHandles handles;
  auto const earlier = connected();
  auto const later = connected();
  handles.activate("a", {earlier, configAt("tcp://earlier:1")});

  handles.activate("a", {later, configAt("tcp://later:1")});

  EXPECT_EQ(later, handles.connection());
  EXPECT_EQ("tcp://later:1", handles.config().settings.endpoint);
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ(1, earlier->cancelled);
}

TEST(ConnectionHandlesTest, activateSupersedesTheKeptConnectionOfTheHandle) {
  ConnectionHandles handles;
  auto const kept = connected();
  handles.keep("a", {kept, configAt("tcp://kept:1")});
  auto const later = connected();

  handles.activate("a", {later, configAt("tcp://later:1")});

  EXPECT_EQ(later, handles.connection());
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ(1, kept->cancelled);
  EXPECT_EQ(0, later->cancelled);
}

TEST(ConnectionHandlesTest, activatingTheKeptConnectionOfTheHandleKeepsIt) {
  ConnectionHandles handles;
  auto const kept = connected();
  handles.keep("a", {kept, configAt("tcp://kept:1")});

  handles.activate("a", {kept, configAt("tcp://kept:1")});

  EXPECT_EQ(kept, handles.connection());
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ(0, kept->cancelled);
}

TEST(ConnectionHandlesTest, activatingTheActiveConnectionAgainKeepsIt) {
  ConnectionHandles handles;
  auto const connection = connected();
  handles.activate("a", {connection, configAt("tcp://a:1")});

  handles.activate("a", {connection, configAt("tcp://a:1")});

  EXPECT_EQ(connection, handles.connection());
  EXPECT_EQ(0, connection->cancelled);
}

TEST(ConnectionHandlesTest, activateDoesNotKeepAClosedPreviousConnection) {
  ConnectionHandles handles;
  auto const previous = connected();
  handles.activate("a", {previous, configAt("tcp://a:1")});
  previous->cancel();

  handles.activate("b", {connected(), configAt("tcp://b:1")});

  EXPECT_TRUE(handles.inactive().empty());
}

TEST(ConnectionHandlesTest, switchingBackRestoresConnectionAndConfig) {
  ConnectionHandles handles;
  auto const a = connected();
  auto const b = connected();
  handles.activate("a", {a, configAt("tcp://a:1")});
  handles.activate("b", {b, configAt("tcp://b:1")});

  handles.activate("a", *handles.take("a"));

  EXPECT_EQ(a, handles.connection());
  EXPECT_EQ("tcp://a:1", handles.config().settings.endpoint);
  EXPECT_EQ("a", handles.activeHandle());
  ASSERT_EQ(1u, handles.inactive().size());
  EXPECT_EQ(b, handles.inactive().at("b").connection);
}

TEST(ConnectionHandlesTest, switchingBackRestoresTheWholeConfiguration) {
  ConnectionHandles handles;
  auto const obtainedAt = JwtClock::time_point{std::chrono::seconds{100}};
  auto const expiresAt = obtainedAt + std::chrono::hours{1};
  ConnectionConfig alice;
  alice.builder.endpoint("tcp://127.0.0.1:8529");
  alice.builder.jwtToken("token of alice");
  alice.builder.authenticationType(fuerte::AuthenticationType::Jwt);
  alice.renewal = TokenRenewal{.kind = TokenRenewal::Kind::kLogin,
                               .token = JwtTokenState{.token = "token of alice",
                                                      .obtainedAt = obtainedAt,
                                                      .expiresAt = expiresAt}};
  alice.settings = ConnectionSettings{.endpoint = "tcp://localhost:8529",
                                      .username = "alice",
                                      .password = "secret",
                                      .databaseName = "orders"};
  handles.activate("alice", {connected(), alice});
  handles.activate("b", {connected(), configAt("tcp://b:1")});

  handles.activate("alice", *handles.take("alice"));

  auto const& restored = handles.config();
  EXPECT_EQ("http+tcp://127.0.0.1:8529", restored.builder.normalizedEndpoint());
  EXPECT_EQ("token of alice", restored.builder.jwtToken());
  EXPECT_EQ(fuerte::AuthenticationType::Jwt,
            restored.builder.authenticationType());
  EXPECT_EQ(TokenRenewal::Kind::kLogin, restored.renewal.kind);
  EXPECT_EQ("token of alice", restored.renewal.token.token);
  EXPECT_EQ(obtainedAt, restored.renewal.token.obtainedAt);
  EXPECT_EQ(expiresAt, restored.renewal.token.expiresAt);
  // as the client gave it, unlike the normalized endpoint of the builder
  EXPECT_EQ("tcp://localhost:8529", restored.settings.endpoint);
  EXPECT_EQ("alice", restored.settings.username);
  EXPECT_EQ("secret", restored.settings.password);
  EXPECT_EQ("orders", restored.settings.databaseName);
}

TEST(ConnectionHandlesTest, configOfTheActiveEntryIsTheOneToConnectWithNext) {
  ConnectionHandles handles;
  handles.activate("a", {connected(), configAt("tcp://a:1")});
  handles.deactivate();

  // retargeting after deactivate leaves the kept entry as it was
  handles.config().settings.endpoint = "tcp://next:1";
  handles.config().builder.jwtToken("next token");

  EXPECT_EQ("tcp://next:1", handles.config().settings.endpoint);
  auto const& kept = handles.inactive().at("a").config;
  EXPECT_EQ("tcp://a:1", kept.settings.endpoint);
  EXPECT_EQ("", kept.builder.jwtToken());
}

// deactivate, dropActive, clear

TEST(ConnectionHandlesTest, deactivateKeepsTheConnectionAndTheConfig) {
  ConnectionHandles handles;
  auto const connection = connected();
  handles.activate("a", {connection, configAt("tcp://a:1")});

  handles.deactivate();

  EXPECT_EQ(nullptr, handles.connection());
  EXPECT_EQ("", handles.activeHandle());
  EXPECT_EQ("tcp://a:1", handles.config().settings.endpoint);
  EXPECT_EQ(connection, handles.inactive().at("a").connection);
}

TEST(ConnectionHandlesTest, deactivateWithoutActiveConnectionChangesNothing) {
  ConnectionHandles handles;
  handles.config() = configAt("tcp://next:1");

  handles.deactivate();

  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ("tcp://next:1", handles.config().settings.endpoint);
}

TEST(ConnectionHandlesTest, dropActiveCancelsTheConnectionWithoutKeepingIt) {
  ConnectionHandles handles;
  auto const connection = connected();
  handles.activate("a", {connection, configAt("tcp://a:1")});

  handles.dropActive();

  EXPECT_EQ(nullptr, handles.connection());
  EXPECT_EQ("", handles.activeHandle());
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ("tcp://a:1", handles.config().settings.endpoint);
  EXPECT_EQ(1, connection->cancelled);
}

TEST(ConnectionHandlesTest, dropActiveWithoutActiveConnectionChangesNothing) {
  ConnectionHandles handles;
  handles.config() = configAt("tcp://next:1");

  handles.dropActive();

  EXPECT_EQ(nullptr, handles.connection());
  EXPECT_EQ("tcp://next:1", handles.config().settings.endpoint);
}

TEST(ConnectionHandlesTest, clearCancelsAllConnectionsButKeepsTheConfig) {
  ConnectionHandles handles;
  auto const a = connected();
  auto const b = connected();
  handles.activate("a", {a, configAt("tcp://a:1")});
  handles.activate("b", {b, configAt("tcp://b:1")});

  handles.clear();

  EXPECT_EQ(nullptr, handles.connection());
  EXPECT_EQ("", handles.activeHandle());
  EXPECT_TRUE(handles.inactive().empty());
  EXPECT_EQ("tcp://b:1", handles.config().settings.endpoint);
  EXPECT_EQ(1, a->cancelled);
  EXPECT_EQ(1, b->cancelled);
}

// the active connection is replaced only via activate, deactivate, dropActive
// and clear, which uphold at most one connection per handle
static_assert(
    std::is_same_v<decltype(std::declval<ConnectionHandles&>().connection()),
                   std::shared_ptr<fuerte::Connection> const&>);
