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

#include "HotBackup.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterHotBackup.h"
#include "Cluster/ServerState.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"

#ifdef USE_ENTERPRISE
#include "Enterprise/RocksDBEngine/RocksDBHotBackup/RocksDBHotBackup.h"
#include "Enterprise/StorageEngine/HotBackupFeature.h"
#endif

namespace arangodb {

HotBackup::HotBackup(application_features::ApplicationServer& server)
#ifdef USE_ENTERPRISE
    : _server(server) {
#else
{
#endif
  if (ServerState::instance()->isCoordinator()) {
    _engine = BACKUP_ENGINE::CLUSTER;
  } else {
    _engine = BACKUP_ENGINE::ROCKSDB;
  }
}

arangodb::Result HotBackup::execute(std::string const& command,
                                    VPackSlice const payload,
                                    VPackBuilder& report) {
  arangodb::Result res(TRI_ERROR_NOT_IMPLEMENTED,
                       "hot backup not implemented for this storage engine");
  switch (_engine) {
    case BACKUP_ENGINE::ROCKSDB:
      res = executeDBServer(command, payload, report);
      break;
    case BACKUP_ENGINE::CLUSTER:
      res = executeCoordinator(command, payload, report);
      break;
  }

  LOG_SECURITY_IF("c748f", WARN, Logger::BACKUP, LogSecurity::SystemErrors,
                  res.fail() && (command == "create" || command == "restore"))
      << "hot backup " << command << " failed: " << res.errorMessage();
  return res;
}

arangodb::Result HotBackup::executeDBServer(std::string const& command,
                                            VPackSlice const payload,
                                            VPackBuilder& report) {
  // Either on a dbserver or we are in the (un)lock command
  TRI_ASSERT(_engine != BACKUP_ENGINE::CLUSTER || command == "lock" ||
             command == "unlock");
#ifdef USE_ENTERPRISE
  auto& feature = _server.getFeature<HotBackupFeature>();
  auto operation =
      RocksDBHotBackup::operationFactory(feature, command, payload, report);

  if (operation->valid()) {
    operation->execute();
  }

  operation->doAuditLog();

  // if !valid() then !success() already set
  if (!operation->success()) {
    return {operation->restResponseError(), operation->errorMessage()};
  }
#endif

  return {};
}

arangodb::Result HotBackup::executeCoordinator(std::string const& command,
                                               VPackSlice const payload,
                                               VPackBuilder& report) {
#ifdef USE_ENTERPRISE
  auto& feature = _server.getFeature<ClusterFeature>();
  if (command == "create") {
    return hotBackupCoordinator(feature, payload, report);
  } else if (command == "lock" || command == "unlock") {
    // forward to dbserver part
    return executeDBServer(command, payload, report);
  } else if (command == "restore") {
    return hotRestoreCoordinator(feature, payload, report);
  } else if (command == "delete") {
    return deleteHotBackupsOnCoordinator(feature, payload, report);
  } else if (command == "list") {
    return listHotBackupsOnCoordinator(feature, payload, report);
  } else if (command == "upload") {
    return uploadBackupsOnCoordinator(feature, payload, report);
  } else if (command == "download") {
    return downloadBackupsOnCoordinator(feature, payload, report);
  } else {
    return arangodb::Result(TRI_ERROR_NOT_IMPLEMENTED,
                            command + " is not implemented on coordinators");
  }
#else
  // We'll never get here
  return arangodb::Result();
#endif
}

}  // namespace arangodb
