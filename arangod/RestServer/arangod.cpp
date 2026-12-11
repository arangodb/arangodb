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

#include "RestServer/ArangodServer.h"

#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <pthread.h>
#include <unistd.h>

#include "Basics/ArangoGlobalContext.h"
#include "Basics/application-exit.h"
#include "Basics/directories.h"
#include "Basics/files.h"
#include "Cluster/ServerState.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "RestServer/FedRAMPHigh.h"
#include "RestServer/PrivilegeFeature.h"
#include "RestServer/RestartAction.h"
#include "ProgramOptions/ProgramOptions.h"
#include "Rest/Version.h"
#include "Utils/ExecContext.h"
#include "VectorIndex/Feature/Feature.h"

using namespace arangodb;

/// @brief detects FedRAMP High mode from the environment, and aborts the
/// startup if the environment variable has an invalid value.
static bool detectFedRAMPHigh() {
  std::string value;
  if (!TRI_GETENV(kFedRAMPHighEnvVar, value)) {
    return false;
  }
  auto enabled = isFedRAMPHighEnabled(value);
  if (enabled.fail()) {
    LOG_TOPIC("a3f1c", FATAL, Logger::STARTUP) << enabled.errorMessage();
    FATAL_ERROR_EXIT();
  }
  return enabled.get();
}

static int runServer(int argc, char** argv, ArangoGlobalContext& context) {
  try {
    auto dataSourceRegistry =
        std::make_shared<crash_handler::DataSourceRegistry>();
    auto crashDumpManager =
        std::make_shared<crash_handler::DumpManager>(dataSourceRegistry);
    crash_handler::CrashHandler crashHandler(crashDumpManager);
    // Initializes the crash handler and starts its thread.

    std::string name = context.binaryName();

    auto options = std::make_shared<arangodb::options::ProgramOptions>(
        argv[0], "Usage: " + name + " [<options>]",
        "For more information use:", SBIN_DIRECTORY);

    bool const fedRAMPHigh = detectFedRAMPHigh();

    int ret{EXIT_FAILURE};
    ArangodServer server{options,    SBIN_DIRECTORY,   std::move(name),
                         &ret,       crashDumpManager, dataSourceRegistry,
                         fedRAMPHigh};
    ServerState state{server};

    server.addReporter(
        {[&server](ArangodServer::State state) {
           crash_handler::CrashHandler::setState(
               ArangodServer::stringifyState(state));

           if (state == ArangodServer::State::IN_START) {
             // drop privileges before starting features
             server.getFeature<PrivilegeFeature>().dropPrivilegesPermanently();
           }
         },
         {}});

    // Everything the application server runs on this thread -- feature
    // preparation and start (including recovery, upgrade, and bootstrap),
    // the wait loop, and shutdown -- acts on behalf of the server itself,
    // not on behalf of any user, and must therefore run as Superuser.
    ExecContextSuperuserScope superuserScope;

    try {
      server.run(argc, argv);
    } catch (std::exception const& ex) {
      LOG_TOPIC("5d508", ERR, Logger::FIXME)
          << "arangod terminated because of an exception: " << ex.what();
      ret = EXIT_FAILURE;
    } catch (...) {
      LOG_TOPIC("3c63a", ERR, Logger::FIXME)
          << "arangod terminated because of an exception of "
             "unknown type";
      ret = EXIT_FAILURE;
    }

    Logger::flush();
    // CrashHandler will be deactivated here automatically by its destructor
    return context.exit(ret);
  } catch (std::exception const& ex) {
    LOG_TOPIC("8afa8", ERR, Logger::FIXME)
        << "arangod terminated because of an exception: " << ex.what();
  } catch (...) {
    LOG_TOPIC("c444c", ERR, Logger::FIXME)
        << "arangod terminated because of an exception of "
           "unknown type";
  }
  exit(EXIT_FAILURE);
}

// The following is a hack which is currently (September 2019) needed to
// let our static executables compiled with libmusl and gcc 8.3.0 properly
// detect that we are a multi-threaded application.
// See https://gcc.gnu.org/bugzilla/show_bug.cgi?id=91737 for developments
// in gcc/libgcc to address this issue.

static void* g(void* p) { return p; }

static void gg() {}

static void f() {
  pthread_t t;
  pthread_create(&t, nullptr, g, nullptr);
  pthread_cancel(t);
  pthread_join(t, nullptr);
  static pthread_once_t once_control = PTHREAD_ONCE_INIT;
  pthread_once(&once_control, gg);
}

int main(int argc, char* argv[]) {
  // Do not delete this! See above for an explanation.
  if (argc >= 1 && strcmp(argv[0], "not a/valid name") == 0) {
    f();
  }

  auto workdir = std::filesystem::current_path();

  ArangoGlobalContext context(argc, argv, SBIN_DIRECTORY);
  rest::Version::Values.merge(VectorIndexFeature::versionDetails());

  arangodb::restartAction = nullptr;

  int res = runServer(argc, argv, context);
  if (res != 0) {
    return res;
  }
  if (arangodb::restartAction == nullptr) {
    return 0;
  }
  try {
    res = (*arangodb::restartAction)();
  } catch (...) {
    res = -1;
  }
  delete arangodb::restartAction;
  if (res != 0) {
    std::cerr << "FATAL: RestartAction returned non-zero exit status: " << res
              << ", giving up." << std::endl;
    return res;
  }
  // It is not clear if we want to do the following under Linux and OSX,
  // it is a clean way to restart from scratch with the same process ID,
  // so the process does not have to be terminated. On Windows, we have
  // to do this because the solution below is not possible. In these
  // cases, we need outside help to get the process restarted.
  res = chdir(workdir.c_str());
  if (res != 0) {
    std::cerr << "WARNING: could not change into directory '"
              << workdir.string() << "'" << std::endl;
  }
  if (execvp(argv[0], argv) == -1) {
    std::cerr << "WARNING: could not execvp ourselves, restore will not work!"
              << std::endl;
  }
}
