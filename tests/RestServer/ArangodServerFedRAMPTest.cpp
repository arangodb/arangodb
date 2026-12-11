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

#include "Mocks/Death_Test.h"

#include "Logger/Logger.h"
#include "Logger/LoggerOptions.h"
#include "Logger/LoggerOptionsProvider.h"
#include "ProgramOptions/ArgumentParser.h"
#include "ProgramOptions/ProgramOptions.h"
#include "RestServer/ArangodServer.h"
#include "RestServer/FedRAMPHigh.h"
#include "RestServer/QueryRegistryFeatureOptions.h"
#include "RestServer/QueryRegistryOptionsProvider.h"
#include "Transaction/Options.h"

#include <velocypack/Parser.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace arangodb;

namespace {

/// @brief exposes the startup steps of ArangodServer that run before any
/// features are created, so that tests can drive them like server::run() does.
class TestArangodServer final : public ArangodServer {
 public:
  using ArangodServer::ArangodServer;
  using ArangodServer::getOptions;

  void declareParseAndProcessOptions(std::vector<std::string> args) {
    declareOptions();
    // without this, a missing configuration file aborts the startup
    args.insert(args.begin(), {"arangod", "--configuration", "none"});
    std::vector<char*> argv;
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    parseOptions(static_cast<int>(argv.size()), argv.data());
    processOptions();
  }
};

std::unique_ptr<TestArangodServer> makeServer(bool fedRAMPHigh) {
  return std::make_unique<TestArangodServer>(
      std::make_shared<options::ProgramOptions>("arangod", "", "", ""), "",
      "arangod", nullptr, nullptr, nullptr, fedRAMPHigh);
}

/// @brief runs the option handling of the server startup. processing the
/// options has global side effects (e.g. log levels, server role), so this
/// must only be called in the child process of a death test.
void startUp(bool fedRAMPHigh, std::vector<std::string> args) {
  disableCoredump();
  // as in the early server startup, the logger is inactive. it then writes to
  // stderr, which is what death tests can match.
  Logger::shutdown();
  makeServer(fedRAMPHigh)->declareParseAndProcessOptions(std::move(args));
}

/// @brief parses `args` as command line with the real logger option
/// declarations.
LoggerOptions parseLoggerOptions(std::vector<std::string> args) {
  LoggerOptionsProvider provider;
  auto programOptions =
      std::make_shared<options::ProgramOptions>("arangod", "", "", "");
  provider.declareOptions(programOptions);

  args.insert(args.begin(), "arangod");
  std::vector<char*> argv;
  for (auto& arg : args) {
    argv.push_back(arg.data());
  }
  EXPECT_TRUE(options::ArgumentParser(programOptions.get())
                  .parse(static_cast<int>(argv.size()), argv.data()));
  return provider.options();
}

}  // namespace

TEST(FedRAMPHighEnabledTest, off_means_disabled) {
  auto result = isFedRAMPHighEnabled("off");
  ASSERT_TRUE(result.ok());
  EXPECT_FALSE(result.get());
}

TEST(FedRAMPHighEnabledTest, on_means_enabled) {
  auto result = isFedRAMPHighEnabled("on");
  ASSERT_TRUE(result.ok());
  EXPECT_TRUE(result.get());
}

// a mistyped value must never silently select a mode, so everything except
// the exact spellings "on" and "off" is invalid.
TEST(FedRAMPHighEnabledTest, any_other_value_is_invalid) {
  for (std::string_view value :
       {"", "1", "0", "true", "false", "ON", "Off", " on", "on ", "onn"}) {
    auto result = isFedRAMPHighEnabled(value);
    EXPECT_TRUE(result.fail()) << "value: '" << value << "'";
    EXPECT_EQ(result.errorNumber(), TRI_ERROR_BAD_PARAMETER)
        << "value: '" << value << "'";
  }
}

// -----------------------------------------------------------------------------
// --SECTION--                                     FedRAMP High logger options
// -----------------------------------------------------------------------------

TEST(FedRAMPHighLoggerOptionsTest, option_forces_security_events) {
  // the default is false, so that true can only come from the option
  EXPECT_TRUE(parseLoggerOptions({"--log.always-log-security-events", "true"})
                  .alwaysLogSecurityEvents);
}

TEST(FedRAMPHighLoggerOptionsTest, check_requires_forced_security_events) {
  LoggerOptions options;
  options.alwaysLogSecurityEvents = true;
  EXPECT_TRUE(checkFedRAMPHighLoggerOptions(options).ok());

  options.alwaysLogSecurityEvents = false;
  auto result = checkFedRAMPHighLoggerOptions(options);
  EXPECT_TRUE(result.fail());
  EXPECT_EQ(result.errorNumber(), TRI_ERROR_BAD_PARAMETER);
}

// -----------------------------------------------------------------------------
// --SECTION--                                      FedRAMP High query options
// -----------------------------------------------------------------------------

TEST(FedRAMPHighQueryOptionsTest, check_requires_require_with) {
  QueryRegistryFeatureOptions options;
  options.requireWith = true;
  EXPECT_TRUE(checkFedRAMPHighQueryOptions(options).ok());

  options.requireWith = false;
  auto result = checkFedRAMPHighQueryOptions(options);
  EXPECT_TRUE(result.fail());
  EXPECT_EQ(result.errorNumber(), TRI_ERROR_BAD_PARAMETER);
}

TEST(FedRAMPHighQueryOptionsTest, implicit_reads_stay_allowed_without_fedramp) {
  transaction::Options options;
  auto body = velocypack::Parser::fromJson(R"({"allowImplicit": true})");
  EXPECT_TRUE(options.applyUserRestrictions(body->slice()).ok());
  EXPECT_TRUE(options.allowImplicitCollectionsForRead);
}

// -----------------------------------------------------------------------------
// --SECTION--                                  FedRAMP High mode of the server
// -----------------------------------------------------------------------------

TEST(ArangodServerFedRAMPDeathTest,
     fedramp_high_aborts_if_forced_security_events_are_disabled) {
  EXPECT_EXIT(startUp(true, {"--log.always-log-security-events", "false"}),
              ::testing::ExitedWithCode(EXIT_FAILURE),
              "'--log.always-log-security-events' must not be set to false in "
              "FedRAMP High mode");
}

TEST(ArangodServerFedRAMPTest, fedramp_high_changes_logger_option_defaults) {
  EXPECT_TRUE(makeServer(true)
                  ->getOptions<LoggerOptionsProvider>()
                  .alwaysLogSecurityEvents);
}

TEST(ArangodServerFedRAMPDeathTest,
     fedramp_high_aborts_if_require_with_is_disabled) {
  EXPECT_EXIT(startUp(true, {"--query.require-with", "false"}),
              ::testing::ExitedWithCode(EXIT_FAILURE),
              "--query.require-with must not be set to false in FedRAMP High "
              "mode");
}

TEST(ArangodServerFedRAMPTest, fedramp_high_changes_query_option_defaults) {
  EXPECT_TRUE(
      makeServer(true)->getOptions<QueryRegistryOptionsProvider>().requireWith);
}

// the startup forbids implicit reads process-wide, so this runs in a child
// process. the child exits with 0 only if every expectation holds.
TEST(ArangodServerFedRAMPDeathTest, fedramp_high_forbids_implicit_reads) {
  EXPECT_EXIT(
      {
        startUp(true, {});
        auto allowed =
            velocypack::Parser::fromJson(R"({"allowImplicit": true})");
        auto unset = velocypack::Parser::fromJson("{}");
        transaction::Options rejected;
        transaction::Options forced;
        bool const ok = rejected.applyUserRestrictions(allowed->slice())
                            .is(TRI_ERROR_BAD_PARAMETER) &&
                        forced.applyUserRestrictions(unset->slice()).ok() &&
                        !forced.allowImplicitCollectionsForRead;
        std::exit(ok ? EXIT_SUCCESS : EXIT_FAILURE);
      },
      ::testing::ExitedWithCode(EXIT_SUCCESS), "");
}
