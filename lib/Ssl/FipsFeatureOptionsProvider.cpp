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

#include "FipsFeatureOptionsProvider.h"

#include "Basics/application-exit.h"
#include "Logger/Logger.h"
#include "Logger/LogMacros.h"

#include "ProgramOptions/Parameters.h"
#include "ProgramOptions/ProgramOptions.h"

namespace arangodb {

using namespace arangodb::options;

void FipsFeatureOptionsProvider::declareOptionsImpl(
    std::shared_ptr<ProgramOptions> options, FipsFeatureOptions& opts) {
  options
      ->addOption("--server.fips-enable",
                  "Whether to restrict the server to FIPS 140-3 approved "
                  "cryptography by loading the OpenSSL FIPS provider.",
                  new BooleanParameter(&opts.enableFips),
                  arangodb::options::makeFlags(
                      arangodb::options::Flags::DefaultNoComponents,
                      arangodb::options::Flags::OnAll,
                      arangodb::options::Flags::Uncommon))
      .setIntroducedIn(40000)
      .setLongDescription(R"(If set to `true`, the server loads the OpenSSL
FIPS provider on startup, before any TLS context is created, and makes it the
default for all cryptographic operations of OpenSSL. Only FIPS-approved
algorithms can be used afterwards.

The following features are not available in FIPS mode, and the server refuses
to start if you configure them:

- TLS-encrypted endpoints (`https://` or `ssl://` in `--server.endpoint`). The
  `--tls.keyfile` and `--tls.cafile` options are ignored. To encrypt
  connections, terminate TLS outside of the server, for example, in a proxy or
  service mesh. This also applies to the communication between the servers of
  a cluster. To stay FIPS-compliant, the proxy or service mesh needs to use
  FIPS-validated cryptography, too.
- Encryption at rest (the `--rocksdb.encryption-*` options) and the encryption
  of temporary files (`--temp.intermediate-results-encryption`). To protect the
  data on disk, encrypt the underlying volume or block device instead, which
  covers all files of the server. To stay FIPS-compliant, use FIPS-validated
  encryption for this, too.

The provider is loaded from `/opt/lib/ossl-modules/fips.so` with the
configuration in `/opt/ssl/fips-only.cnf`, which includes the
`/opt/ssl/fipsmodule.cnf` file generated for the installed module with
`openssl fipsinstall`. The server refuses to start if any of these files is
missing or if the provider cannot be loaded. The FIPS Docker images contain
these files, and their entrypoint sets this option if the `USE_FIPS`
environment variable is set (the default in these images).

This option is only available in builds with FIPS support. Other builds refuse
to start if it is set to `true`.)");
}

void FipsFeatureOptionsProvider::validateOptionsImpl(
    std::shared_ptr<ProgramOptions>,
    [[maybe_unused]] FipsFeatureOptions& options) {
#ifndef USE_FIPS
  if (options.enableFips) {
    LOG_TOPIC("f4567", FATAL, arangodb::Logger::SSL)
        << "This build does not support FIPS. "
        << "Remove the --server.fips-enable options or use a FIPS supported "
           "build.";
    FATAL_ERROR_EXIT();
  }
#endif  // USE_FIPS
}

}  // namespace arangodb
