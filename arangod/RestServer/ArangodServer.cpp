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
////////////////////////////////////////////////////////////////////////////////

#include "Logger/Logger.h"
#include "Metrics/MetricsFeature.h"
#include "RestServer/ArangodServer.h"

#include <functional>
#include <type_traits>

#include "Basics/application-exit.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "RestServer/FedRAMPHigh.h"
#include "RocksDBEngine/ISortingPolicy.h"
#include "Transaction/Options.h"

// The list of includes for the features is defined in the following file -
// please add new includes there!
#include "RestServer/arangod_includes.h"

namespace arangodb {

using namespace arangodb::application_features;

namespace {
// the rest of what this used to list is now conditionally registered instead
auto const kNonServerFeatures =
    std::array{std::type_index(typeid(ClusterFeature))};

// decouples RocksDBEngine from needing AgencyFeature to exist
struct SortingPolicy final : public ISortingPolicy {
  explicit SortingPolicy(bool agencyActivated)
      : _agencyActivated(agencyActivated) {}

  basics::VelocyPackHelper::SortingMethod getSortingMethod()
      const noexcept override {
    return _agencyActivated ? basics::VelocyPackHelper::SortingMethod::Correct
                            : basics::VelocyPackHelper::SortingMethod::Legacy;
  }

  bool _agencyActivated;
};

void applyAgencyRocksDBMemoryLimits(
    options::ProgramOptions::ProcessingResult const& result,
    RocksDBOptionFeatureOptions& rocksdbOptions) {
  if (!result.touched("--rocksdb.block-cache-size")) {
    rocksdbOptions.blockCacheSize =
        std::min(rocksdbOptions.blockCacheSize, uint64_t{1} << 30);  // 1 GiB
  }
  if (!result.touched("--rocksdb.total-write-buffer-size")) {
    rocksdbOptions.totalWriteBufferSize = std::min(
        rocksdbOptions.totalWriteBufferSize, uint64_t{512} << 20);  // 512 MiB
  }
}

void assertNoTLSWithFips(
    [[maybe_unused]] FipsFeatureOptions const& fipsOptions,
    [[maybe_unused]] EndpointFeatureOptions const& endpointOptions,
    [[maybe_unused]] SslServerOptions& sslServerOptions) {
  if (fipsOptions.enableFips) {
    bool const hasSslEndpoint =
        std::ranges::any_of(endpointOptions.endpoints, Endpoint::hasSslPrefix);
    if (hasSslEndpoint) {
      LOG_TOPIC("dfe35", FATAL, Logger::STARTUP)
          << "--server.fips-enable was provided. "
          << "Please remove TLS/SSL endpoints.";
      FATAL_ERROR_EXIT();
    }
    // No endpoints have ssl enabled, remove the tls options.
    sslServerOptions.cafile.reset();
    sslServerOptions.keyfile.reset();
  }
}

void assertNoEncryptionAtRestWithFips(
    [[maybe_unused]] FipsFeatureOptions const& fipsOptions,
    [[maybe_unused]] RocksDBEngineOptions const& rocksDBEngineOptions,
    [[maybe_unused]] EncryptionOptions const& encryptionOptions,
    [[maybe_unused]] TemporaryStorageFeatureOptions const& tempStorageOptions) {
#ifdef USE_ENTERPRISE
  if (fipsOptions.enableFips) {
    auto const& eeRocksDBOptions = rocksDBEngineOptions.eeOptions;
    // Whatever combination we have here, the moment this is true it means that
    // the customer provided some argument regarding encryption-at-rest.
    // We do not allow that with FIPS enabled.
    bool const rocksDBEncryptionAtRestRequested =
        eeRocksDBOptions.optionKeyFile.has_value() ||
        eeRocksDBOptions.optionKeyGenerator.has_value() ||
        eeRocksDBOptions.optionKeyFolder.has_value() ||
        eeRocksDBOptions.optionGenerateRandomKey ||
        eeRocksDBOptions.encryptionKeyRotationEnabled;
    bool const encryptionFeatureRequested =
        encryptionOptions.keyFile.has_value() ||
        encryptionOptions.keyGenerator.has_value();
    if (rocksDBEncryptionAtRestRequested || encryptionFeatureRequested ||
        tempStorageOptions.useEncryption) {
      LOG_TOPIC("dbf29", FATAL, Logger::STARTUP)
          << "--server.fips-enable was provided. "
          << "Please remove everything related to encryption at rest.";
      FATAL_ERROR_EXIT();
    }
  }
#endif  // USE_ENTERPRISE
}

}  // namespace

ArangodServer::ArangodServer(
    std::shared_ptr<options::ProgramOptions> options, char const* binaryPath,
    std::string binaryName, int* ret,
    std::shared_ptr<crash_handler::DumpManager> dumpManager,
    std::shared_ptr<crash_handler::DataSourceRegistry> dataSourceRegistry,
    bool fedRAMPHigh)
    : OptionProvidingServer<ArangodOptionProviders>(options, binaryPath,
                                                    std::move(binaryName), ret),
      _fedRAMPHigh(fedRAMPHigh),
      _dumpManager(dumpManager),
      _dataSourceRegistry(dataSourceRegistry) {
  if (_fedRAMPHigh) {
    // options are declared after construction, so this is the place to change
    // their defaults. they are checked in
    // processFedRAMPHighOptions()/processOptions().
    applyFedRAMPHighLoggerDefaults(mutableOptions<LoggerOptionsProvider>());
    applyFedRAMPHighFipsDefaults(mutableOptions<FipsFeatureOptionsProvider>());
    applyFedRAMPHighQueryDefaults(
        mutableOptions<QueryRegistryOptionsProvider>());
  }
}

void ArangodServer::processFedRAMPHighOptions() {
  if (!_fedRAMPHigh) {
    return;
  }

  LOG_SECURITY("7eed3", INFO, Logger::STARTUP,
               LogSecurity::ConfigurationChanges)
      << "FedRAMP High mode is enabled (environment variable '"
      << kFedRAMPHighEnvVar << "' is set to 'on')";

  if (auto const result =
          checkFedRAMPHighLoggerOptions(getOptions<LoggerOptionsProvider>());
      result.fail()) {
    LOG_TOPIC("74d25", FATAL, Logger::STARTUP) << result.errorMessage();
    FATAL_ERROR_EXIT();
  }
  if (auto const result =
          checkFedRAMPHighFipsOptions(getOptions<FipsFeatureOptionsProvider>());
      result.fail()) {
    LOG_TOPIC("74d26", FATAL, Logger::STARTUP) << result.errorMessage();
    FATAL_ERROR_EXIT();
  }
  if (auto const result = checkFedRAMPHighQueryOptions(
          getOptions<QueryRegistryOptionsProvider>());
      result.fail()) {
    LOG_TOPIC("74d27", FATAL, Logger::STARTUP) << result.errorMessage();
    FATAL_ERROR_EXIT();
  }
  transaction::Options::forbidImplicitCollectionsForRead();
}

void ArangodServer::processOptions() {
  OptionProvidingServer<ArangodOptionProviders>::processOptions();

  // must run after the OptionProvidingServer::processOptions() call above,
  // so that the final values of the options are checked.
  processFedRAMPHighOptions();

#ifdef ARANGODB_HAVE_FORK
  if (getOptions<SupervisorOptionsProvider>().supervisor) {
    mutableOptions<DaemonOptionsProvider>().daemon = true;
  }
#endif
  Logger::setKeepLogrotate(
      getOptions<LogRotateOptionsProvider>().keepLogRotate);

  // must run after the OptionProvidingServer::processOptions() call above,
  // since ClusterOptions::enableCluster is only resolved there, and before
  // validateOptions(), since unmigrated features still read the role there
  auto const& clusterOptions = getOptions<ClusterOptionsProvider>();
  ServerState::instance()->setRole(
      resolveRole(clusterOptions, getOptions<AgencyOptionsProvider>()));

  if (!clusterOptions.enableCluster) {
    ServerState::instance()->findHost("localhost");
  } else {
    std::string fallback = clusterOptions.myEndpoint;
    auto pos = fallback.find("://");
    if (pos != std::string::npos) {
      fallback = fallback.substr(pos + 3);
    }
    pos = fallback.rfind(':');
    if (pos != std::string::npos) {
      fallback.resize(pos);
    }
    ServerState::instance()->findHost(fallback);
  }

  // RBAC has no non-hardened mode. Force the flag on rather than rejecting the
  // combination, so that `--server.harden` simply has no effect once RBAC is
  // enabled.
  if (!getOptions<AuthenticationOptionsProvider>()
           .externalRbacService.empty()) {
    if (options()->processingResult().touched("--server.harden") &&
        !getOptions<security::ServerSecurityOptionsProvider>()
             .hardenedRestApi) {
      LOG_TOPIC("f3e1c", WARN, Logger::STARTUP)
          << "RBAC is enabled, but REST API is not hardened: "
             "RBAC implies --server.harden=true - forcing hardened REST API";
    }
    mutableOptions<security::ServerSecurityOptionsProvider>().hardenedRestApi =
        true;
  }

  // Cap RocksDB memory defaults on agency agents unless explicitly configured.
  auto const& agencyOptions = getOptions<AgencyOptionsProvider>();
  if (agencyOptions.activated) {
    applyAgencyRocksDBMemoryLimits(
        options()->processingResult(),
        mutableOptions<RocksDBOptionFeatureOptionsProvider>());
  }

  auto const& fipsOptions = getOptions<FipsFeatureOptionsProvider>();
  auto const& endpointOptions = getOptions<EndpointOptionsProvider>();
  auto& sslServerOption = mutableOptions<SslServerOptionsProvider>();
  assertNoTLSWithFips(fipsOptions, endpointOptions, sslServerOption);
  auto const& rocksDBEngineOptions = getOptions<RocksDBEngineOptionsProvider>();
  auto const& encryptionOptions = getOptions<EncryptionOptionsProvider>();
  auto const& tempStorageOptions =
      getOptions<TemporaryStorageOptionsProvider>();
  assertNoEncryptionAtRestWithFips(fipsOptions, rocksDBEngineOptions,
                                   encryptionOptions, tempStorageOptions);
}

void ArangodServer::validateOptions() {
  OptionProvidingServer<ArangodOptionProviders>::validateOptions();

  if (getOptions<check_version::CheckVersionOptionsProvider>().checkVersion &&
      getOptions<UpgradeOptionsProvider>().upgrade) {
    LOG_TOPIC("a25b0", FATAL, Logger::FIXME)
        << "cannot specify both '--database.check-version' and "
           "'--database.auto-upgrade'";
    FATAL_ERROR_EXIT();
  }
}

void ArangodServer::prepare() {
  OptionProvidingServer<ArangodOptionProviders>::prepare();

  // Only now are the log appenders set up. Startup options cannot be changed
  // at runtime, so logging the effective configuration once per start serves
  // as the configuration change record. DEBUG level, because the line is
  // large and only needed as a security event (which is logged regardless of
  // level if required).
  LOG_SECURITY("1a12a", DEBUG, Logger::CONFIG,
               LogSecurity::ConfigurationChanges)
      << "effective startup configuration: "
      << options(options::ProgramOptions::defaultOptionsFilter)
             .slice()
             .toJson();
}

ServerState::RoleEnum ArangodServer::resolveRole(
    ClusterOptions const& clusterOptions, AgencyOptions const& agencyOptions) {
  if (agencyOptions.activated && !clusterOptions.myRole.empty()) {
    LOG_TOPIC("a3f61", FATAL, Logger::CLUSTER)
        << "cannot specify both '--agency.activate true' and "
           "'--cluster.my-role': an agent cannot also be assigned a "
           "separate cluster role";
    FATAL_ERROR_EXIT();
  }
  if (agencyOptions.activated) {
    return ServerState::ROLE_AGENT;
  }
  if (!clusterOptions.enableCluster) {
    return ServerState::ROLE_SINGLE;
  }
  if (!clusterOptions.myRole.empty()) {
    return ServerState::stringToRole(clusterOptions.myRole);
  }
  LOG_TOPIC("26795", FATAL, Logger::CLUSTER)
      << "unable to determine server role: cluster is enabled via "
         "'--cluster.agency-endpoint' but '--cluster.my-role' was not "
         "specified";
  FATAL_ERROR_EXIT();
}

void ArangodServer::addFeatures() {
  // Adding the Phases - these must come first and in this order
  addFeature<AgencyFeaturePhase>();
  auto& comm = addFeature<CommunicationFeaturePhase>();
  addFeature<AqlFeaturePhase>();
  addFeature<BasicFeaturePhaseServer>();
  addFeature<ClusterFeaturePhase>();
  addFeature<DatabaseFeaturePhase>();
  addFeature<FinalFeaturePhase>();
  addFeature<GreetingsFeaturePhase>(std::false_type{});
  addFeature<ServerFeaturePhase>();

  auto& metrics = addFeature<metrics::MetricsFeature>(
      LazyApplicationFeatureReference<QueryRegistryFeature>(*this),
      LazyApplicationFeatureReference<metrics::ClusterMetricsFeature>(*this),
      LazyApplicationFeatureReference<ClusterFeature>(*this),
      getOptions<metrics::MetricsOptionsProvider>());
  addFeature<metrics::ClusterMetricsFeature>(
      getOptions<metrics::ClusterMetricsOptionsProvider>());
  bool const agencyActivated = getOptions<AgencyOptionsProvider>().activated;
  addFeature<ApiRecordingFeature>(_dataSourceRegistry, metrics,
                                  getOptions<ApiRecordingOptionsProvider>());
  addFeature<AqlFeature>();
  addFeature<async_registry::Feature>(
      _dataSourceRegistry, getOptions<async_registry::OptionsProvider>());
  addFeature<activities::Feature>(_dataSourceRegistry,
                                  getOptions<activities::OptionsProvider>());
  auto& authentication = addFeature<AuthenticationFeature>(
      getOptions<AuthenticationOptionsProvider>());
#ifdef TRI_HAVE_GETRLIMIT
  addFeature<BumpFileDescriptorsFeature>(
      getOptions<ServerBumpFileDescriptorsOptionsProvider>());
#endif
  auto& cacheOptionsFeature = addFeature<CacheOptionsFeature>(
      getOptions<CacheFeatureOptionsProvider>());
  auto& sharedPRNGFeature = addFeature<SharedPRNGFeature>();
  auto& cacheManager = addFeature<CacheManagerFeature>(
      cacheOptionsFeature, sharedPRNGFeature.getPRNG());
  auto& clusterFeature =
      addFeature<ClusterFeature>(metrics, getOptions<ClusterOptionsProvider>());
  addFeature<CrashHandlerFeature>(
      _dumpManager, getOptions<crash_handler::CrashHandlerOptionsProvider>());
  auto& database =
      addFeature<DatabaseFeature>(getOptions<DatabaseOptionsProvider>());
  auto& clusterUpgradeFeature = addFeature<ClusterUpgradeFeature>(
      database, getOptions<upgrade::ClusterUpgradeOptionsProvider>());
  addFeature<ConfigFeature>(getOptions<ConfigOptionsProvider>());
  // init-db/restore-admin/check-version/upgrade don't need a real server
  bool const initDatabase =
      getOptions<InitDatabaseOptionsProvider>().initDatabase ||
      getOptions<InitDatabaseOptionsProvider>().restoreAdmin;
  bool const checkVersion =
      getOptions<check_version::CheckVersionOptionsProvider>().checkVersion;
  bool const upgrade = getOptions<UpgradeOptionsProvider>().upgrade;
  bool const isCoordinator = ServerState::instance()->isCoordinator();
  bool const auxMode = initDatabase || checkVersion || upgrade;
  bool const skipBootstrap = upgrade && !isCoordinator;
  // coordinator upgrade only sheds Daemon/Supervisor/Greetings, not more
  bool const skipNonServerFeatures =
      initDatabase || checkVersion || skipBootstrap;
  bool const enableDaemonSupervisor = !auxMode;
  addFeature<CpuUsageFeature>();
  auto& databasePath = addFeature<DatabasePathFeature>(
      getOptions<DatabasePathOptionsProvider>());
  auto& dumpLimits =
      addFeature<DumpLimitsFeature>(getOptions<DumpLimitsOptionsProvider>());
  addFeature<CollectionSampleFeature>(
      metrics, getOptions<CollectionSampleOptionsProvider>());
  if (!skipNonServerFeatures) {
    addFeature<HttpEndpointProvider, EndpointFeature>(
        getOptions<EndpointOptionsProvider>());
  }
  auto& systemDatabaseFeature = addFeature<SystemDatabaseFeature>();
  addFeature<EnvironmentFeature>();
  addFeature<FileSystemFeature>(getOptions<FileSystemOptionsProvider>());
  auto& flush = addFeature<FlushFeature>(metrics);
  addFeature<FortuneFeature>(getOptions<fortune::FortuneOptionsProvider>());
  auto& generalServer = addFeature<GeneralServerFeature>(
      metrics, getOptions<GeneralServerOptionsProvider>(),
      getOptions<LogApiOptionsProvider>());
  if (skipNonServerFeatures) {
    generalServer.disable();
  }
  if (!auxMode) {
    addFeature<GreetingsFeature>();
  }
  addFeature<LanguageCheckFeature>();
  addFeature<LanguageFeature>(getOptions<LanguageOptionsProvider>());
  addFeature<TimeZoneFeature>();
  addFeature<LockfileFeature>();
  if (!skipNonServerFeatures) {
    addFeature<LogBufferFeature>(metrics,
                                 getOptions<LogBufferOptionsProvider>());
  }
  addFeature<LoggerFeature>(true, getOptions<LoggerOptionsProvider>());
  addFeature<MaintenanceFeature>(&clusterFeature,
                                 getOptions<MaintenanceOptionsProvider>());
  addFeature<MaxMapCountFeature>();
  auto& networkFeature =
      addFeature<NetworkFeature>(metrics, getOptions<NetworkOptionsProvider>());
  addFeature<OptionsCheckFeature>();
  addFeature<PrivilegeFeature>(getOptions<PrivilegeOptionsProvider>());
  addFeature<QueryRegistryFeature>(metrics,
                                   getOptions<QueryRegistryOptionsProvider>());
  addFeature<RandomFeature>(getOptions<RandomOptionsProvider>());
  addFeature<ReplicationFeature>(comm, metrics,
                                 getOptions<ReplicationOptionsProvider>());
  auto& replicatedLogFeature = addFeature<ReplicatedLogFeature>(
      getOptions<replication2::ReplicatedLogOptionsProvider>());
  addFeature<ReplicationMetricsFeature>(metrics);
  addFeature<ReplicationTimeoutFeature>(
      getOptions<ReplicationTimeoutOptionsProvider>());
  auto& scheduler =
      addFeature<SchedulerFeature>(metrics, sharedPRNGFeature.getPRNG(),
                                   getOptions<SchedulerOptionsProvider>());
  addFeature<VectorIndexFeature>(database,
                                 getOptions<vector_index::OptionsProvider>());
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  if (!skipNonServerFeatures) {
    addFeature<ProcessEnvironmentFeature>(
        std::string{_binaryName},
        getOptions<ProcessEnvironmentOptionsProvider>());
  }
#endif
  if (!skipBootstrap) {
    addFeature<BootstrapFeature>(
        clusterFeature, database, &systemDatabaseFeature,
        &clusterUpgradeFeature,
        getOptions<bootstrap::BootstrapOptionsProvider>());
  }
  if (!skipNonServerFeatures) {
    addFeature<ServerFeature>(_ret, getOptions<ServerOptionsProvider>());
  }
  addFeature<ServerIdFeature>();
  addFeature<ServerSecurityFeature>(
      getOptions<security::ServerSecurityOptionsProvider>());
  addFeature<ShardingFeature>();
  addFeature<ShellColorsFeature>();
  addFeature<SoftShutdownFeature>();
  addFeature<SslFeature>();
  addFeature<TempFeature>(std::string{_binaryName},
                          getOptions<TempOptionsProvider>());
  addFeature<TemporaryStorageFeature>(
      databasePath, getOptions<TemporaryStorageOptionsProvider>());
  addFeature<TtlFeature>(getOptions<TtlOptionsProvider>());
  addFeature<ViewTypesFeature>();
  auto& aqlFunctionFeature = addFeature<aql::AqlFunctionFeature>();
  addFeature<aql::OptimizerRulesFeature>(
      getOptions<aql::OptimizerRulesOptionsProvider>());
  addFeature<aql::QueryInfoLoggerFeature>(
      getOptions<aql::QueryInfoLoggerOptionsProvider>());
  auto& rocksdbCacheRefill = addFeature<RocksDBIndexCacheRefillFeature>(
      database, &clusterFeature, metrics,
      getOptions<RocksDBIndexCacheRefillOptionsProvider>());
#ifdef TRI_HAVE_GETRLIMIT
  addFeature<FileDescriptorsFeature>(
      metrics, getOptions<file_descriptors::FileDescriptorsOptionsProvider>());
#endif
#ifdef ARANGODB_HAVE_FORK
  if (enableDaemonSupervisor) {
    addFeature<DaemonFeature>(getOptions<DaemonOptionsProvider>());
    addFeature<SupervisorFeature>(getOptions<SupervisorOptionsProvider>());
  }
#endif
#ifdef USE_ENTERPRISE
  addFeature<AuditFeature>(getOptions<AuditOptionsProvider>());
  addFeature<LicenseFeature>(databasePath,
                             getOptions<LicenseOptionsProvider>());
  addFeature<RCloneFeature>(getOptions<RCloneOptionsProvider>());
  addFeature<HotBackupFeature>(getOptions<HotBackupOptionsProvider>());
  addFeature<EncryptionFeature>(getOptions<EncryptionOptionsProvider>());
  if (!skipNonServerFeatures) {
    addFeature<SslServerFeature, SslServerFeatureEE>(
        getOptions<SslServerOptionsProvider>(),
        getOptions<SslServerEEOptionsProvider>());
  }
#else
  if (!skipNonServerFeatures) {
    addFeature<SslServerFeature>(getOptions<SslServerOptionsProvider>());
  }
#endif
  addFeature<RbacFeature>(authentication);
  if (agencyActivated) {
    addFeature<AgencyFeature>(getOptions<AgencyOptionsProvider>());
  } else {
    addFeature<iresearch::IResearchAnalyzerFeature>(
        iresearch::IResearchAnalyzerFeature::Dependencies{
            .databaseFeature = database,
            .systemDatabase = systemDatabaseFeature,
            .networkFeature = &networkFeature,
            .clusterFeature = &clusterFeature,
            .schedulerFeature = &scheduler,
            .aqlFunctionFeature = &aqlFunctionFeature,
        });
    // an agency has no need for ArangoSearch
    addFeature<iresearch::IResearchFeature>(
        metrics, getOptions<iresearch::IResearchOptionsProvider>());
  }
  addFeature<CheckVersionFeature>(
      _ret, kNonServerFeatures,
      getOptions<check_version::CheckVersionOptionsProvider>());
  addFeature<InitDatabaseFeature>(kNonServerFeatures,
                                  getOptions<InitDatabaseOptionsProvider>());
  addFeature<UpgradeFeature>(_ret, kNonServerFeatures,
                             getOptions<UpgradeOptionsProvider>());
  auto& rocksdbOption = addFeature<RocksDBOptionFeature>(
      getOptions<RocksDBOptionFeatureOptionsProvider>());
  StorageEngine& engine = std::invoke([&]() -> StorageEngine& {
    if (ServerState::instance()->isCoordinator()) {
      return addFeature<StorageEngine, ClusterEngine>(clusterFeature, database,
                                                      metrics);
    } else {
      static SortingPolicy const sortingPolicy(agencyActivated);
      return addFeature<StorageEngine, RocksDBEngine>(
          rocksdbOption, metrics, databasePath, flush, dumpLimits,
          replication2::EnableReplication2 ? &replicatedLogFeature : nullptr,
          scheduler, database, database, rocksdbCacheRefill, cacheManager,
          sortingPolicy, getOptions<RocksDBEngineOptionsProvider>());
    }
  });
  addFeature<transaction::ManagerFeature>(
      metrics, engine, getOptions<transaction::ManagerOptionsProvider>());
  addFeature<replication2::replicated_state::ReplicatedStateAppFeature>();
  addFeature<replication2::replicated_state::black_hole::
                 BlackHoleStateMachineFeature>();
  addFeature<
      replication2::replicated_state::document::DocumentStateMachineFeature>();

  addFeature<FipsFeature>(getOptions<FipsFeatureOptionsProvider>());
}

}  // namespace arangodb
