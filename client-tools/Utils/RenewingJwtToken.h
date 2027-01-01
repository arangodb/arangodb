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

#include "Basics/ResultT.h"

#include <velocypack/Slice.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace arangodb {
namespace httpclient {
class SimpleHttpResult;
}

/**
 * The full jwt token
 */
using JwtToken = std::string;

/**
 * Wall clock of JWT expiry: the "exp" claim is an absolute time since epoch
 */
using JwtClock = std::chrono::system_clock;

/**
 * Snapshot of a JWT that is renewed via POST /_open/auth or /_open/auth/renew
 */
struct JwtTokenState {
  JwtToken token;
  /// when the token was received
  JwtClock::time_point obtainedAt;
  /// "exp" claim of the token; nullopt means it never expires and is never
  /// renewed
  std::optional<JwtClock::time_point> expiresAt;
  /// earliest time for the next renewal request; set after a request that
  /// yielded no token
  JwtClock::time_point nextAttemptAt;
};

/**
 * Outcome of one POST to /_open/auth or /_open/auth/renew
 *
 * ok(token): the server issued a token. ok(nullopt): the server issued none,
 * because a renewal is not yet due or authentication is disabled.
 * error: the request failed.
 */
using TokenOutcome = ResultT<std::optional<JwtToken>>;

/// Time to wait after a renewal request that yielded no token
constexpr auto kRenewalRetryInterval = std::chrono::seconds{5};

/**
 * State of a token obtained at now
 */
auto tokenStateFor(JwtToken token, JwtClock::time_point now) -> JwtTokenState;

/**
 * Whether a renewal request should be sent now
 *
 * Due once the token is within renewalThreshold of its expiry, but never
 * before half of its lifetime has passed (so a threshold above the lifetime
 * does not renew on every request) and never before nextAttemptAt.
 */
auto isRenewalDue(JwtTokenState const& state, JwtClock::time_point now,
                  JwtClock::duration renewalThreshold) -> bool;

/**
 * Folds one renewal outcome into the state
 *
 * A new token replaces the old one. Otherwise the token is kept and the
 * next attempt is scheduled kRenewalRetryInterval later. now is when the
 * attempt completed, lest a slow failure schedule its retry in the past.
 */
auto applyRenewal(JwtTokenState state, TokenOutcome const& outcome,
                  JwtClock::time_point now) -> JwtTokenState;

/**
 * Obtains a successor of the token in state, via renew or login
 *
 * A token that is still valid is renewed, which sends no password. One that
 * has expired, or whose renewal the server refuses, requires logging in
 * again. Other renewal errors, such as timeouts or HTTP 5xx, are returned,
 * so that applyRenewal() schedules a retry instead of sending the password
 * to a failing server.
 */
auto renewOrLogin(JwtTokenState const& state, JwtClock::time_point now,
                  std::function<TokenOutcome()> const& renew,
                  std::function<TokenOutcome()> const& login) -> TokenOutcome;

/**
 * The request a token reply answers
 */
enum class TokenRequest {
  /// POST /_open/auth with credentials
  kAuthenticate,
  /// POST /_open/auth/renew with the current token
  kRenew,
};

/**
 * The path the request is POSTed to
 */
auto tokenPath(TokenRequest request) -> char const*;

/**
 * Interprets the reply to a POST to /_open/auth or /_open/auth/renew
 *
 * body is the parsed reply body, or None if it is empty or no valid JSON.
 * Like HttpResponseChecker, only HTTP status 400 and up is an error. A server
 * that has authentication disabled issues no token, nor does one that does
 * not implement /_open/auth (HTTP 404 or 501 to an authenticate request).
 * /_open/auth/renew answers HTTP 404 to a token it does not accept; that and
 * HTTP 401 or 403 are reported as TRI_ERROR_HTTP_UNAUTHORIZED, whatever the
 * error number in the body.
 */
auto parseTokenReply(TokenRequest request, int httpStatus,
                     velocypack::Slice body) -> TokenOutcome;

/**
 * Interprets the HTTP reply of a POST to /_open/auth or /_open/auth/renew
 */
auto parseTokenResponse(TokenRequest request,
                        httpclient::SimpleHttpResult const& response)
    -> TokenOutcome;

/**
 * Thread-safe holder of a user JWT that is renewed before it expires
 *
 * Example:
 *   auto token = std::make_shared<RenewingJwtToken>(
 *       initialToken,
 *       [](JwtToken const& current) { return postRenewWith(current); },
 *       std::chrono::seconds{300}, &JwtClock::now);
 *   params.setJwtProvider([token] { return token->current(); });
 *   auto const renewal = BackgroundJwtRenewal{token, std::chrono::seconds{1}};
 *
 * Renewal happens only in renewIfDue(), which is meant to be driven by one
 * background thread. current() never waits for a renewal request.
 */
class RenewingJwtToken {
 public:
  /// obtains a new token, via POST /_open/auth/renew with the current token or
  /// via POST /_open/auth with credentials
  using Renewer = std::function<TokenOutcome(JwtToken const& currentToken)>;
  /// tells the current time; injectable for tests
  using TimeSource = std::function<JwtClock::time_point()>;

  RenewingJwtToken(JwtToken initialToken, Renewer renewer,
                   JwtClock::duration renewalThreshold, TimeSource now);

  /**
   * Token to send now
   */
  auto current() -> JwtToken;

  /**
   * Renews the token if due
   *
   * The renewal request runs unlocked, so current() keeps answering with the
   * still valid token meanwhile. Meant to be called from a single thread.
   */
  void renewIfDue();

  /**
   * Changes how long before expiry the token is renewed
   *
   * Takes effect at the next renewIfDue().
   */
  void setRenewalThreshold(JwtClock::duration renewalThreshold);

 private:
  std::mutex _mutex;
  JwtTokenState _state;
  Renewer _renewer;
  JwtClock::duration _renewalThreshold;
  TimeSource _now;
};

}  // namespace arangodb
