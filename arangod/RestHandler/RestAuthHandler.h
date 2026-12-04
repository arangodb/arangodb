////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2024 ArangoDB GmbH, Cologne, Germany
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
#include "RestHandler/RestVocbaseBaseHandler.h"

#include <velocypack/Slice.h>

#include <chrono>

namespace arangodb {
namespace auth {
class UserManager;
}
class RestAuthHandler : public RestVocbaseBaseHandler {
 public:
  RestAuthHandler(application_features::ApplicationServer&, GeneralRequest*,
                  GeneralResponse*);

 public:
  char const* name() const override final { return "RestAuthHandler"; }
  RequestLane lane() const override final { return RequestLane::CLIENT_SLOW; }
  RestStatus execute() override;

 protected:
  async<RestHandler::AuthenticationGrant> checkUserAuthentication()
      const override;
  async<Result> checkApiVersionAccess() const override { co_return Result{}; }
  async<Result> checkDatabaseAccess() const override { co_return Result{}; }

 private:
  struct IssuedJwt {
    // as resolved by the user manager, which can differ from the given user
    // name, e.g. when logging in with an access token
    std::string user;
    std::string jwt;
    double expirySeconds;
  };

  ResultT<IssuedJwt> issueJwt(auth::UserManager& um, velocypack::Slice body,
                              std::string const& username) const;
  std::string generateJwt(std::string const& username,
                          std::chrono::seconds expiryTime) const;
};
}  // namespace arangodb
