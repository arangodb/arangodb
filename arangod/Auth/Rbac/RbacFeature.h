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

#include "ApplicationFeatures/ApplicationFeature.h"
#include "Auth/Rbac/Clock.h"

#include <atomic>
#include <memory>

namespace arangodb::rbac {
struct Service;
}

namespace arangodb {
class AuthenticationFeature;

class RbacFeature final : public application_features::ApplicationFeature {
 public:
  static constexpr auto name() noexcept -> std::string_view { return "Rbac"; }

  explicit RbacFeature(application_features::ApplicationServer& server,
                       AuthenticationFeature& authenticationFeature);
  ~RbacFeature() override;

  void prepare() override;
  void unprepare() override;

  /// @brief returns the rbac::Service, or nullptr if RBAC is not enabled
  [[nodiscard]] auto service() const noexcept -> rbac::Service*;

  [[nodiscard]] bool rbacEnabled() const noexcept;

 private:
  AuthenticationFeature& _authenticationFeature;
  std::unique_ptr<rbac::Service> _service;
  rbac::clock::SteadyClock _clock = rbac::clock::SteadyClock{};
};

}  // namespace arangodb
