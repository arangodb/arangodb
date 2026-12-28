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

#include "RestHandler/RestReplicationHandler.h"

#include "Replication/utilities.h"
#include "RocksDBEngine/RocksDBReplicationContextGuard.h"
#include "RocksDBEngine/RocksDBReplicationManager.h"

namespace arangodb {

/// @brief replication request handler
class RocksDBRestReplicationHandler : public RestReplicationHandler {
 public:
  RocksDBRestReplicationHandler(application_features::ApplicationServer&,
                                GeneralRequest*, GeneralResponse*);

 public:
  char const* name() const override final {
    return "RocksDBRestReplicationHandler";
  }

 private:
  /// @brief look up a batch the current caller is allowed to use
  RocksDBReplicationContextGuard findBatch(
      RocksDBReplicationId id,
      double ttl = replutils::BatchInfo::DefaultTimeout);

  /// @brief handle a batch command
  futures::Future<futures::Unit> handleCommandBatch() override;

  /// @brief return the inventory (current replication and collection state)
  void handleCommandInventory() override;

  /// @brief produce list of keys for a specific collection
  futures::Future<futures::Unit> handleCommandCreateKeys() override;

  /// @brief returns a key range
  void handleCommandGetKeys() override;

  /// @brief returns date for a key range
  void handleCommandFetchKeys() override;

  /// @brief remove a list of keys for a specific collection
  void handleCommandRemoveKeys() override;

  /// @brief handle a dump command for a specific collection
  void handleCommandDump() override;

  /// @brief return the revision tree for a given collection, if available
  void handleCommandRevisionTree() override;

 private:
  /// Manage RocksDBReplicationContext containing the dump state for the initial
  /// sync and incremental sync
  RocksDBReplicationManager* _manager;
  uint64_t _quickKeysNumDocsLimit;

#ifdef ARANGODB_ENABLE_FAILURE_TESTS
  void adjustQuickKeysNumDocsLimit();
#endif
};
}  // namespace arangodb
