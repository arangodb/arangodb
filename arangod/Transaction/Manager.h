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

#include "Basics/ReadLocker.h"
#include "Basics/ReadWriteLock.h"
#include "Basics/ReadWriteSpinLock.h"
#include "Basics/Result.h"
#include "Cluster/CallbackGuard.h"
#include "Futures/Future.h"
#include "Logger/LogMacros.h"
#include "Transaction/ManagedContext.h"
#include "Transaction/ManagerFeatureOptions.h"
#include "Transaction/OperationOrigin.h"
#include "Transaction/Status.h"
#include "VocBase/AccessMode.h"
#include "VocBase/Identifiers/DataSourceId.h"
#include "VocBase/Identifiers/TransactionId.h"

#include <absl/hash/hash.h>

#include <atomic>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace arangodb {
class TransactionState;

namespace application_features {
class ApplicationServer;
}  // namespace application_features

namespace metrics {
class Counter;
}  // namespace metrics

namespace velocypack {
class Builder;
class Slice;
}  // namespace velocypack

namespace transaction {
class Context;
class CounterGuard;
class Hints;
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
class History;
#endif
struct Options;

struct IManager {
  virtual ~IManager() = default;
  // database is taken by value: implementations are coroutines, which keep
  // reference parameters as references across suspension points
  virtual futures::Future<Result> abortManagedTrx(TransactionId,
                                                  std::string database) = 0;
};

/// @brief Tracks TransactionState instances
class Manager final : public IManager {
  friend class CounterGuard;

  static constexpr size_t numBuckets = 16;
  static constexpr double tombstoneTTL = 10.0 * 60.0;  // 10 minutes

  enum class MetaType : uint8_t {
    Managed = 1,        /// global single shard db transaction
    StandaloneAQL = 2,  /// used for a standalone transaction (AQL standalone)
    Tombstone = 3  /// used to ensure we can acknowledge double commits / aborts
  };

  static std::string_view typeName(MetaType type);

  struct ManagedTrx {
    ManagedTrx(ManagerFeatureOptions const& options, MetaType type, double ttl,
               std::shared_ptr<TransactionState> state,
               arangodb::cluster::CallbackGuard rGuard);
    ~ManagedTrx();

    bool hasPerformedIntermediateCommits() const noexcept;
    /// @brief whether the transaction's time-to-live has run out
    bool expired() const noexcept;
    void updateExpiry() noexcept;
    /// @brief mark the transaction for abortion. it is aborted by
    /// returnManagedTrx() once its current user returns it, or by the next
    /// garbage collection run otherwise. must be called under the bucket's
    /// write lock
    void softAbort() noexcept;
    /// @brief whether the transaction was soft-aborted
    bool aborted() const noexcept;

    /// @brief managed, AQL or tombstone
    MetaType type;
    /// @brief whether or not the transaction has performed any intermediate
    /// commits
    bool intermediateCommits;
    /// @brief whether or not the transaction did expire at least once
    bool wasExpired;
    /// @brief whether or not the transaction was soft-aborted, i.e. marked
    /// to be aborted as soon as it is no longer in use
    bool softAborted;
    /// @brief number of (reading) side users of the transaction. this number
    /// is currently only increased on DB servers when they handle incoming
    /// requests by the AQL document function. while this number is > 0, there
    /// are still read requests ongoing, and the transaction status cannot be
    /// changed to committed/aborted.
    std::atomic<uint32_t> sideUsers;
    /// @brief  final TRX state that is valid if this is a tombstone
    /// necessary to avoid getting error on a 'diamond' commit or accidentally
    /// repeated commit / abort messages
    transaction::Status finalStatus;
    /// time-to-live extension for the transaction. will be added
    /// every time the transaction is touched
    double const timeToLive;
    // timestamp when this transaction expires
    double expiryTime;
    /// Transaction, may be nullptr
    std::shared_ptr<TransactionState> state;
    /// callback guard, to abort the transaction once the
    /// coordinator dies/restarts
    arangodb::cluster::CallbackGuard rGuard;
    /// user owning the transaction
    std::string const user;
    /// database in which the transaction operates
    std::string db;
    /// informational string about the original transaction.
    /// will be cleared once the transaction gets turned into
    /// a tombstone
    std::string context;
    /// ids of the collections the transaction was started with. set once in
    /// storeManagedState() under the bucket's write lock and not changed
    /// afterwards, so it can be read under the bucket lock alone, even while
    /// the transaction is in use. collections added at runtime are not
    /// recorded here
    std::vector<DataSourceId> collections;
    /// cheap usage lock for _state
    mutable basics::ReadWriteSpinLock rwlock;
  };

 public:
  Manager(Manager const&) = delete;
  Manager& operator=(Manager const&) = delete;

  Manager(application_features::ApplicationServer& server,
          ManagerFeatureOptions options, metrics::Counter& expiredTransactions);
  ~Manager();

  static constexpr double idleTTLDBServer = 5 * 60.0;  //  5 minutes

  // register a transaction
  std::shared_ptr<CounterGuard> registerTransaction(TransactionId transactionId,
                                                    bool isReadOnlyTransaction,
                                                    bool isFollowerTransaction);

  uint64_t getActiveTransactionCount() const noexcept;

  void disallowInserts() noexcept {
    _disallowInserts.store(true, std::memory_order_release);
  }

  arangodb::cluster::CallbackGuard buildCallbackGuard(
      TransactionState const& state);

  /// @brief register a AQL transaction
  void registerAQLTrx(std::shared_ptr<TransactionState> const&);
  void unregisterAQLTrx(TransactionId tid) noexcept;

  /// @brief create managed transaction, also generate a tranactionId
  futures::Future<ResultT<TransactionId>> createManagedTrx(
      Database& vocbase, velocypack::Slice trxOpts,
      OperationOrigin operationOrigin, bool allowDirtyReads);

  /// @brief ensure managed transaction, either use the one on the given tid
  ///        or create a new one with the given tid
  futures::Future<Result> ensureManagedTrx(Database& vocbase, TransactionId tid,
                                           velocypack::Slice trxOpts,
                                           OperationOrigin operationOrigin,
                                           bool isFollowerTransaction);

  /// @brief ensure managed transaction, either use the one on the given tid
  ///        or create a new one with the given tid
  futures::Future<Result> ensureManagedTrx(
      Database& vocbase, TransactionId tid,
      std::vector<std::string> const& readCollections,
      std::vector<std::string> const& writeCollections,
      std::vector<std::string> const& exclusiveCollections, Options options,
      OperationOrigin operationOrigin, double ttl);

  futures::Future<Result> beginTransaction(
      transaction::Hints hints, std::shared_ptr<TransactionState>& state);

  /// @brief lease the transaction, increases nesting
  futures::Future<std::shared_ptr<transaction::Context>> leaseManagedTrx(
      TransactionId tid, AccessMode::Type mode, bool isSideUser);
  void returnManagedTrx(TransactionId, bool isSideUser) noexcept;

  /// @brief get the meta transaction state
  transaction::Status getManagedTrxStatus(TransactionId) const;

  futures::Future<Result> commitManagedTrx(TransactionId, std::string database);
  futures::Future<Result> abortManagedTrx(TransactionId,
                                          std::string database) override;

  /// @brief collect forgotten transactions
  bool garbageCollect(bool abortAll);

#ifdef ARANGODB_USE_GOOGLE_TESTS
  /// @brief test-only access to softAbortManagedTrx()
  bool softAbortManagedTrxForTesting(TransactionId tid) noexcept {
    return softAbortManagedTrx(tid);
  }
#endif

  /// @brief a managed transaction selected for a bulk operation
  struct SelectedTrx {
    TransactionId tid;
    std::string owner;
  };

  /// @brief the managed transactions matching `select`
  ///
  /// `select` runs under the registry locks, so it must be cheap and must not
  /// ask the authorization service; decide permissions on the result instead
  std::vector<SelectedTrx> selectManagedTrx(
      std::function<bool(TransactionState const&, std::string const&)> const&
          select) const;

  /// @brief aborts the given transactions without a permission check: the
  /// caller selected them and decided the permission already. Returns whether
  /// any transaction was given.
  bool abortSelectedTrx(std::vector<SelectedTrx> const& selected);

  /// @brief abort all transactions matching; the predicate is the only
  /// permission check (see abortSelectedTrx)
  bool abortManagedTrx(
      std::function<bool(TransactionState const&, std::string const&)>);

  /// @brief abort all follower transactions on shard `cid`. Transactions
  /// still in use are waited for, and soft-aborted if they remain in use (see
  /// abortOrSoftAbortManagedTrx()), so that they cannot keep holding the
  /// shard's locks. Unlike selectManagedTrx(), transactions in use are not
  /// skipped. Returns whether any transaction was found.
  futures::Future<bool> abortFollowerTrxOnShard(DataSourceId cid);

  /// @brief abort all managed write transactions
  Result abortAllManagedWriteTrx(std::string_view username, bool fanout);

  /// @brief convert the list of running transactions to a VelocyPack array
  /// the array must be opened already.
  /// will use database and username to fan-out the request to the other
  /// coordinators in a cluster
  void toVelocyPack(arangodb::velocypack::Builder& builder,
                    std::string_view database, std::string_view username,
                    bool fanout, bool details) const;

#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  /// @brief a history of currently ongoing and recently finished
  /// transactions. currently only used for testing. NOT AVAILABLE
  /// IN PRODUCTION!
  History& history() noexcept;
#endif

  // ---------------------------------------------------------------------------
  // Hotbackup Stuff
  // ---------------------------------------------------------------------------

  // temporarily block all transactions from committing
  template<typename TimeOutType>
  bool holdTransactions(TimeOutType timeout) {
    bool ret = false;
    std::unique_lock<std::mutex> guard(_hotbackupMutex);
    if (!_hotbackupCommitLockHeld) {
      LOG_TOPIC("eedda", TRACE, Logger::TRANSACTIONS)
          << "Trying to get write lock to hold transactions...";
      ret = _hotbackupCommitLock.tryLockWriteFor(timeout);
      if (ret) {
        LOG_TOPIC("eeddb", TRACE, Logger::TRANSACTIONS)
            << "Got write lock to hold transactions.";
        _hotbackupCommitLockHeld = true;
      } else {
        LOG_TOPIC("eeddc", TRACE, Logger::TRANSACTIONS)
            << "Did not get write lock to hold transactions.";
      }
    }
    return ret;
  }

  // remove the block
  void releaseTransactions() noexcept;

  using TransactionCommitGuard = basics::ReadLocker<basics::ReadWriteLock>;

  TransactionCommitGuard getTransactionCommitGuard();

  void initiateSoftShutdown() noexcept {
    _softShutdownOngoing.store(true, std::memory_order_relaxed);
  }

 private:
  /// @brief create managed transaction, also generate a tranactionId
  futures::Future<ResultT<TransactionId>> createManagedTrx(
      Database& vocbase, std::vector<std::string> const& readCollections,
      std::vector<std::string> const& writeCollections,
      std::vector<std::string> const& exclusiveCollections, Options options,
      OperationOrigin operationOrigin);

  Result prepareOptions(transaction::Options& options);

  bool isFollowerTransactionOnDBServer(
      transaction::Options const& options) const;

  futures::Future<Result> addCollections(
      Database& vocbase, std::shared_ptr<TransactionState> state,
      std::vector<std::string> const& exclusiveCollections,
      std::vector<std::string> const& writeCollections,
      std::vector<std::string> const& readCollections);

  transaction::Hints ensureHints(transaction::Options& options) const;

  /// @brief performs a status change on a transaction using a timeout
  futures::Future<Result> statusChangeWithTimeout(TransactionId tid,
                                                  std::string database,
                                                  transaction::Status status);

  /// @brief Aborts a managed transaction. Should it be still in
  /// use, soft-abort instead, so it is aborted when its current
  /// user returns it, or by the next garbage collection run
  futures::Future<Result> abortOrSoftAbortManagedTrx(TransactionId tid,
                                                     std::string database);

  /// @brief Mark a managed transaction expired, it is aborted
  /// when it is returned by its current user or by the next garbage
  /// collection run. Returns whether the transaction was found
  bool softAbortManagedTrx(TransactionId tid) noexcept;

  /// @brief hashes the transaction id into a bucket
  inline size_t getBucket(TransactionId tid) const noexcept {
    return absl::Hash<uint64_t>()(tid.id()) % numBuckets;
  }

  std::shared_ptr<ManagedContext> buildManagedContextUnderLock(
      TransactionId tid, ManagedTrx& mtrx);

  /// @brief changes the status of a managed transaction after checking that
  /// the current identity may do so (see canKill, and the owner rule for
  /// commits)
  Result updateTransaction(
      TransactionId tid, transaction::Status status, bool clearServers,
      // TODO - use a better solution
      std::string const& database =
          "" /* leave empty to operate across all databases */);

  /// @brief changes the status of a managed transaction without a permission
  /// check: the caller decided that already (see abortSelectedTrx)
  Result updateAuthorizedTransaction(TransactionId tid,
                                     transaction::Status status,
                                     bool clearServers);

  /// @brief the status change shared by the two functions above; `authorize`
  /// is evaluated under the bucket write lock
  Result updateTransactionIf(
      TransactionId tid, transaction::Status status, bool clearServers,
      std::string const& database,
      std::function<bool(ManagedTrx const&)> const& authorize);

  /// @brief calls the callback function for each managed transaction
  void iterateManagedTrx(
      std::function<void(TransactionId, ManagedTrx const&)> const& callback,
      bool details) const;

  static double ttlForType(ManagerFeatureOptions const& options,
                           Manager::MetaType type);

  bool transactionIdExists(TransactionId tid) const;

  bool storeManagedState(TransactionId tid,
                         std::shared_ptr<arangodb::TransactionState> state,
                         double ttl);

  /// @brief whether the current identity may use `trx`, i.e. operate inside
  /// it (lease and return it)
  bool canUse(ManagedTrx const& trx) const;
  bool canUse(ManagedTrx const& trx, std::string_view database) const;

  /// @brief whether the current identity may see the state of `trx`
  bool canMonitor(ManagedTrx const& trx) const;

  /// @brief whether the current identity may abort `trx`
  bool canKill(ManagedTrx const& trx, std::string_view database) const;

  /// @brief name of the database of the current request context; empty when
  /// the superuser acts without one
  std::string contextDatabaseName() const;

  static std::string buildContextFromState(TransactionState& state,
                                           MetaType type);

 private:
  application_features::ApplicationServer& _server;
  ManagerFeatureOptions const _options;
  metrics::Counter& _expiredTransactions;

  struct {
    // a lock protecting _managed
    mutable basics::ReadWriteLock _lock;

    // managed transactions, seperate lifetime from above
    std::unordered_map<TransactionId, ManagedTrx> _managed;
  } _transactions[numBuckets];

  /// Nr of running transactions
  std::atomic<uint64_t> _nrRunning;

  std::atomic<bool> _disallowInserts;

  std::mutex _hotbackupMutex;  // Makes sure that we only ever get or release
                               // the write lock and adjust _writeLockHeld at
                               // the same time.
  basics::ReadWriteLock _hotbackupCommitLock;
  bool _hotbackupCommitLockHeld;

  double _streamingLockTimeout;

  std::atomic<bool> _softShutdownOngoing;

#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  /// @brief a history of currently ongoing and recently finished
  /// transactions. currently only used for testing. NOT AVAILABLE
  /// IN PRODUCTION!
  std::unique_ptr<History> _history;
#endif
};

// this RAII object is responsible for increasing and decreasing the
// number of running transactions in the manager safely, so that it can't
// be forgotten.
class CounterGuard {
  CounterGuard(CounterGuard const&) = delete;
  CounterGuard& operator=(CounterGuard const&) = delete;

 public:
  explicit CounterGuard(Manager& manager);
  ~CounterGuard();

 private:
  Manager& _manager;
};

}  // namespace transaction
}  // namespace arangodb
