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

#include "ClusterTrxMethods.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Basics/StaticStrings.h"
#include "Basics/StringUtils.h"
#include "Basics/ThreadLocalLeaser.h"
#include "Cluster/ClusterFeature.h"
#include "Cluster/ClusterInfo.h"
#include "Cluster/ClusterMethods.h"
#include "Cluster/FollowerInfo.h"
#include "Futures/Utilities.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "Metrics/Counter.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "Network/Utils.h"
#include "StorageEngine/TransactionCollection.h"
#include "StorageEngine/TransactionState.h"
#include "Transaction/Context.h"
#include "Transaction/Helpers.h"
#include "Transaction/Manager.h"
#include "Transaction/ManagerFeature.h"
#include "Transaction/Methods.h"
#include "Transaction/MethodsApi.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/vocbase.h"
#include "VocBase/VocbaseMetrics.h"

#include <absl/strings/str_cat.h>
#include <velocypack/Slice.h>

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::futures;

namespace {
// Wait 2s to get the Lock in FastPath, otherwise assume dead-lock.
constexpr double kFastPathLockTimeout = 2.0;

void buildTransactionBody(TransactionState& state, ServerID const& server,
                          VPackBuilder& builder) {
  builder.openObject();
  state.options().toVelocyPack(builder);
  builder.add("collections", VPackValue(VPackValueType::Object));
  auto addCollections = [&](const char* key, AccessMode::Type t) {
    size_t numCollections = 0;
    state.allCollections([&](TransactionCollection& col) {
      if (col.accessType() != t) {
        return true;
      }
      if (!state.isCoordinator()) {
        // leader sends transaction to its followers
        TRI_IF_FAILURE("buildTransactionBodyEmpty") {
          return true;  // continue
        }

        if (col.collection()->followers()->contains(server)) {
          if (numCollections == 0) {
            builder.add(key, VPackValue(VPackValueType::Array));
          }
          builder.add(VPackValue(col.collectionName()));
          numCollections++;
        }
      } else {
        // coordinator starts transaction on shard leaders
        std::shared_ptr<ShardMap> shardIds = col.collection()->shardIds();
        for (auto const& pair : *shardIds) {
          TRI_ASSERT(!pair.second.empty());
          // only add shard where server is leader
          if (!pair.second.empty() && pair.second[0] == server) {
            if (numCollections == 0) {
              builder.add(key, VPackValue(VPackValueType::Array));
            }
            builder.add(VPackValue(pair.first));
            numCollections++;
          }
        }
      }
      return true;
    });
    if (numCollections != 0) {
      builder.close();
    }
  };
  addCollections("read", AccessMode::Type::READ);
  addCollections("write", AccessMode::Type::WRITE);
  addCollections("exclusive", AccessMode::Type::EXCLUSIVE);

  builder.close();  // </collections>
  builder.close();  // </openObject>
}

/// @brief lazily begin a transaction on subordinate servers
Future<network::Response> beginTransactionRequest(TransactionState& state,
                                                  ServerID const& server,
                                                  transaction::MethodsApi api) {
  TransactionId tid = state.id().child();
  TRI_ASSERT(!tid.isLegacyTransactionId());

  TRI_ASSERT(!server.starts_with("server:"));

  double const lockTimeout = state.options().lockTimeout;

  VPackBuffer<uint8_t> buffer;
  VPackBuilder builder(buffer);
  buildTransactionBody(state, server, builder);

  network::RequestOptions reqOpts;
  reqOpts.database = state.vocbase().name();
  // set request timeout a little higher than our lock timeout, so that
  // responses that are close to the timeout value have a chance of getting
  // back to us (note: the 5 is arbitrary here, could as well be 3.0 or 10.0)
  reqOpts.timeout = network::Timeout(lockTimeout + 5.0);
  reqOpts.skipScheduler = api == transaction::MethodsApi::Synchronous;

  network::addUserParameter(reqOpts, state.username());

  auto* pool = state.vocbase().server().getFeature<NetworkFeature>().pool();
  network::Headers headers;
  headers.try_emplace(StaticStrings::TransactionId, std::to_string(tid.id()));
  auto body = std::make_shared<std::string>(builder.slice().toJson());
  return network::sendRequestRetry(pool, "server:" + server,
                                   fuerte::RestVerb::Post,
                                   "/_api/transaction/begin", std::move(buffer),
                                   reqOpts, std::move(headers));
}

/// check the transaction cluster response with desited TID and status
Result checkTransactionResult(TransactionId desiredTid,
                              transaction::Status desStatus,
                              network::Response const& resp) {
  Result r = resp.combinedResult();

  if (resp.fail()) {
    // communication error
    return r;
  }

  // whatever we got can contain a success (HTTP 2xx) or an error (HTTP >= 400)
  if (VPackSlice answer = resp.slice();
      (resp.statusCode() == fuerte::StatusOK ||
       resp.statusCode() == fuerte::StatusCreated) &&
      answer.isObject()) {
    VPackSlice idSlice = answer.get({"result", "id"});
    VPackSlice statusSlice = answer.get({"result", "status"});

    if (!idSlice.isString() || !statusSlice.isString()) {
      return r.reset(TRI_ERROR_TRANSACTION_INTERNAL,
                     "transaction has wrong format");
    }

    std::string_view idRef = idSlice.stringView();
    TransactionId tid{StringUtils::uint64(idRef.data(), idRef.size())};
    std::string_view statusRef = statusSlice.stringView();
    if (tid == desiredTid &&
        transaction::statusFromString(statusRef) == desStatus) {
      // all good
      return r.reset();
    }
  }

  if (!r.fail()) {
    r.reset(TRI_ERROR_TRANSACTION_INTERNAL);
  }

  TRI_ASSERT(r.fail());
  std::string msg(" (error while ");
  if (desStatus == transaction::Status::RUNNING) {
    msg.append("beginning transaction on ");
  } else if (desStatus == transaction::Status::COMMITTED) {
    msg.append("committing transaction on ");
  } else if (desStatus == transaction::Status::ABORTED) {
    msg.append("aborting transaction on ");
  }
  msg.append(resp.destination);
  msg.append(")");

  return r.withError([&](result::Error& err) { err.appendErrorMessage(msg); });
}

Future<Result> commitAbortTransaction(arangodb::TransactionState* state,
                                      transaction::Status status,
                                      transaction::MethodsApi api) {
  TRI_ASSERT(state->isRunning());

  if (state->knownServers().empty()) {
    return Result();
  }

  // only commit managed transactions, and AQL leader transactions (on
  // DBServers)
  if (!ClusterTrxMethods::isElCheapo(*state) ||
      (state->isCoordinator() &&
       state->hasHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL))) {
    return Result();
  }
  TRI_ASSERT(!state->isDBServer() || !state->id().isFollowerTransactionId());

  std::optional<arangodb::transaction::Manager::TransactionCommitGuard>
      commitGuard;
  // If the transaction is not read-only, we want to acquire the transaction
  // commit lock as read lock, read-only transactions can just proceed.
  // note that we only need to acquire the commit lock if the transaction
  // is actually about to commit (i.e. no error happened) and not about
  // to abort:
  if (!state->isReadOnlyTransaction() &&
      status == transaction::Status::COMMITTED) {
    commitGuard.emplace(
        transaction::ManagerFeature::manager()->getTransactionCommitGuard());
  }

  network::RequestOptions reqOpts;
  // We intentionally choose the timeout to be 14 minutes on coordinators
  // and 13 minutes on dbservers. It needs to be longer on the coordinator
  // to give the leader a chance to time out earlier than the coordinator.
  // In this case we need to drop a follower, but can proceed with the
  // transaction. Both timeouts are intentionally smaller than the standard
  // intra-cluster timeout of 15 minutes, but are large enough to withstand
  // delays in the network infrastructure.
  if (state->isCoordinator()) {
    reqOpts.timeout = arangodb::network::Timeout(std::chrono::minutes(14));
  } else {
    reqOpts.timeout = arangodb::network::Timeout(std::chrono::minutes(13));
  }
  reqOpts.database = state->vocbase().name();
  reqOpts.skipScheduler = api == transaction::MethodsApi::Synchronous;

  TransactionId tidPlus = state->id().child();
  std::string const path = absl::StrCat("/_api/transaction/", tidPlus.id());
  if (state->isDBServer()) {
    // This is a leader replicating the transaction commit or abort and
    // we should tell the follower that this is a replication operation.
    // It will then execute the request with a higher priority.
    reqOpts.param(StaticStrings::IsSynchronousReplicationString,
                  ServerState::instance()->getId());
  }

  network::Headers headers;
  headers.try_emplace(arangodb::StaticStrings::TransactionId,
                      std::to_string(tidPlus.id()));

  std::string_view stateString;
  fuerte::RestVerb verb;
  if (status == transaction::Status::COMMITTED) {
    stateString = "commit";
    verb = fuerte::RestVerb::Put;
  } else if (status == transaction::Status::ABORTED) {
    stateString = "abort";
    verb = fuerte::RestVerb::Delete;
  } else {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL,
                                   "invalid state for commit/abort operation");
  }
  TRI_ASSERT(!stateString.empty());

  auto* pool = state->vocbase().server().getFeature<NetworkFeature>().pool();
  std::vector<Future<network::Response>> requests;
  requests.reserve(state->knownServers().size());
  for (std::string const& server : state->knownServers()) {
    TRI_ASSERT(!server.starts_with("server:"));
    requests.emplace_back(
        network::sendRequestRetry(pool, "server:" + server, verb, path,
                                  VPackBuffer<uint8_t>(), reqOpts, headers));
  }

  auto fut = futures::collectAll(requests);
  if (api == transaction::MethodsApi::Synchronous) {
    // Wait here if the caller is synchronous, because in this case,
    // skipScheduler is set and we must not execute arbitrary code on the
    // network thread. Waiting here will ensure that the current thread
    // continues execution after the following co_await, and not the network
    // thread resolving the promise.
    fut.wait();
  }
  return std::move(fut).thenValue([=, commitGuard = std::move(commitGuard)](
                                      std::vector<Try<network::Response>>&&
                                          responses) -> Result {
    if (state->isCoordinator()) {
      TRI_ASSERT(state->id().isCoordinatorTransactionId());

      Result error;
      for (Try<arangodb::network::Response> const& tryRes : responses) {
        network::Response const& resp =
            tryRes.get();  // throws exceptions upwards
        Result res = ::checkTransactionResult(tidPlus, status, resp);
        if (res.fail()) {
          LOG_TOPIC("59bb0", ERR, Logger::TRANSACTIONS)
              << " failed to " << stateString << " transaction " << state->id()
              << " on server " << resp.destination;
          error = std::move(res);
          if (resp.fail()) {
            // only on communication error
            state->vocbase().metrics().transactions_lost_subordinates->count();
          }
          break;
        }
      }

      return error;
    }

    TRI_ASSERT(state->isDBServer());
    TRI_ASSERT(state->id().isLeaderTransactionId());

    // A follower decides on its own when to do intermediate commits (IC),
    // independently of the leader. We can have different cases:
    //   1. leader has IC; follower has IC
    //   2. leader has no IC; follower has IC
    //   3. leader has IC; follower has no IC
    // E.g., case 3. can happen if the leader leads two shards that replicate to
    // different followers. Case 2. can happen if two leaders replicate to the
    // same follower. In all these cases we don't know what data has been
    // committed where, so if the trx is aborted, we have to drop the follower
    // to maintain consistency.
    // Cases 1. and 2. are detected because the follower responds with
    // TRI_ERROR_CLUSTER_FOLLOWER_TRANSACTION_COMMIT_PERFORMED (which maps to
    // 409 Conflict). As a result, we attempt to drop that follower. However, to
    // cover 3. we have to check if the leader has performed intermediate
    // commits.
    bool const mustDropAllFollowers =
        status == transaction::Status::ABORTED && state->numCommits() > 0;

    for (Try<arangodb::network::Response> const& tryRes : responses) {
      network::Response const& resp =
          tryRes.get();  // throws exceptions upwards

      Result res = ::checkTransactionResult(tidPlus, status, resp);
      if (res.fail() || mustDropAllFollowers) {  // remove followers for all
                                                 // participating collections
        ServerID follower = resp.serverId();
        LOG_TOPIC("230c3", INFO, Logger::REPLICATION)
            << "synchronous replication of transaction " << stateString
            << " operation: "
            << "dropping follower " << follower
            << " for all participating shards in"
            << " transaction " << state->id().id() << " (status "
            << arangodb::transaction::statusString(status)
            << "), status code: " << static_cast<int>(resp.statusCode())
            << ", message: " << resp.combinedResult().errorMessage()
            << (mustDropAllFollowers
                    ? ", leader has performed intermediate commits"
                    : "");
        state->allCollections([&](TransactionCollection& tc) {
          auto cc = tc.collection();
          if (cc) {
            LOG_SECURITY("709c9", WARN, Logger::REPLICATION,
                         LogSecurity::SystemErrors)
                << "synchronous replication of transaction " << stateString
                << " operation: "
                << "dropping follower " << follower << " for shard "
                << cc->vocbase().name() << "/" << tc.collectionName() << ": "
                << resp.combinedResult().errorMessage();

            Result r = cc->followers()->remove(follower);
            if (r.fail()) {
              LOG_TOPIC("4971f", ERR, Logger::REPLICATION)
                  << "synchronous replication: could not drop follower "
                  << follower << " for shard " << cc->vocbase().name() << "/"
                  << tc.collectionName() << ": " << r.errorMessage();
              if (res.is(TRI_ERROR_CLUSTER_NOT_LEADER)) {
                // In this case, we know that we are not or no longer
                // the leader for this shard. Therefore we need to
                // send a code which let's the coordinator retry.
                res.reset(TRI_ERROR_CLUSTER_SHARD_LEADER_RESIGNED);
              } else {
                // In this case, some other error occurred and we
                // most likely are still the proper leader, so
                // the error needs to be reported and the local
                // transaction must be rolled back.
                res.reset(TRI_ERROR_CLUSTER_COULD_NOT_DROP_FOLLOWER);
              }
            }
          }
          // continue dropping the follower for all shards in this
          // transaction
          return true;
        });
      }
    }
    return Result();  // succeed even if some followers did not commit
  });
}

Future<Result> commitAbortTransaction(transaction::Methods& trx,
                                      transaction::Status status,
                                      transaction::MethodsApi api) {
  arangodb::TransactionState* state = trx.state();
  TRI_ASSERT(trx.isMainTransaction());
  return commitAbortTransaction(state, status, api);
}

}  // namespace

namespace arangodb::ClusterTrxMethods {
using namespace arangodb::futures;

bool IsServerIdLessThan::operator()(ServerID const& lhs,
                                    ServerID const& rhs) const noexcept {
  return TransactionState::ServerIdLessThan(lhs, rhs);
}

/// @brief begin a transaction on all leaders
Future<Result> beginTransactionOnLeaders(
    std::shared_ptr<TransactionState> state,
    ClusterTrxMethods::SortedServersSet leaders, transaction::MethodsApi api) {
  TRI_ASSERT(state->isCoordinator());
  TRI_ASSERT(!state->hasHint(transaction::Hints::Hint::SINGLE_OPERATION));
  Result res;
  if (leaders.empty()) {
    co_return res;
  }

  // If !state->knownServers.empty() => We have already locked something.
  //   We cannot revert fastPath locking and continue over slowpath. (Trx may be
  //   used)
  bool canRevertToSlowPath =
      state->hasHint(transaction::Hints::Hint::ALLOW_FAST_LOCK_ROUND_CLUSTER) &&
      state->knownServers().empty();

  double oldLockTimeout = state->options().lockTimeout;
  {
    if (canRevertToSlowPath) {
      // We first try to do a fast lock, if we cannot get this
      // There is a potential dead lock situation
      // and we revert to a slow locking to be on the safe side.
      state->options().lockTimeout = kFastPathLockTimeout;

      // Run fastPath
      std::vector<Future<network::Response>> requests;
      for (ServerID const& leader : leaders) {
        if (state->knowsServer(leader)) {
          continue;  // already sent a begin transaction there
        }
        TRI_ASSERT(state->options().lockTimeout <= kFastPathLockTimeout);
        requests.emplace_back(::beginTransactionRequest(*state, leader, api));
      }

      // use original lock timeout here
      state->options().lockTimeout = oldLockTimeout;

      if (requests.empty()) {
        co_return res;
      }

      TransactionId const tid = state->id().child();

      auto fut = futures::collectAll(requests);
      if (api == transaction::MethodsApi::Synchronous) {
        // Wait here if the caller is synchronous, because in this case,
        // skipScheduler is set and we must not execute arbitrary code on the
        // network thread. Waiting here will ensure that the current thread
        // continues execution after the following co_await, and not the network
        // thread resolving the promise.
        fut.wait();
      }

      auto responses = co_await std::move(fut);

      // We need to make sure to get() all responses.
      // Otherwise they will eventually resolve and trigger the
      // .then() callback which might be after we left this
      // function. Especially if one response errors with
      // "non-repairable" code so we actually abort here and cannot
      // revert to slow path execution.
      Result fastPathResult{TRI_ERROR_NO_ERROR};
      for (Try<arangodb::network::Response> const& tryRes : responses) {
        network::Response const& resp =
            tryRes.get();  // throws exceptions upwards

        Result res1 =
            ::checkTransactionResult(tid, transaction::Status::RUNNING, resp);
        if (res1.fail()) {
          if (!fastPathResult.fail() ||
              fastPathResult.is(TRI_ERROR_LOCK_TIMEOUT)) {
            fastPathResult = res1;
          }
        } else {
          state->addKnownServer(
              resp.serverId());  // add server id to known list
        }
      }

      if (fastPathResult.isNot(TRI_ERROR_LOCK_TIMEOUT) ||
          !canRevertToSlowPath) {
        // We are either good or we cannot use the slow path.
        // We need to return the result here.
        // We made sure that all servers that reported success are known to the
        // transaction.
        co_return fastPathResult;
      }

      TRI_ASSERT(fastPathResult.is(TRI_ERROR_LOCK_TIMEOUT));

      // abortTransaction on knownServers() and wait for them
      if (!state->knownServers().empty()) {
        Result resetRes = co_await commitAbortTransaction(
            state.get(), transaction::Status::ABORTED, api);
        if (resetRes.fail()) {
          // return here if cleanup failed - this needs to be a success
          co_return resetRes;
        }
      }

      // the following call also clears _knownServers (!)
      state->coordinatorRerollTransactionId();
    }

    // Entering slow path
    TRI_ASSERT(state->options().lockTimeout == oldLockTimeout);

#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
    // Make sure we always maintain the correct ordering of servers
    // here, if we contact them in increasing name, we avoid dead-locks
    std::string serverBefore;
#endif
    // Run slowPath
    for (ServerID const& leader : leaders) {
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
      // If the serverBefore has a smaller ID we allways contact by increasing
      // ID here.
      TRI_ASSERT(TransactionState::ServerIdLessThan(serverBefore, leader));
      serverBefore = leader;
#endif

      auto fut = ::beginTransactionRequest(*state, leader, api);
      if (api == transaction::MethodsApi::Synchronous) {
        // Wait here if the caller is synchronous, because in this case,
        // skipScheduler is set and we must not execute arbitrary code on the
        // network thread. Waiting here will ensure that the current thread
        // continues execution after the following co_await, and not the network
        // thread resolving the promise.
        fut.wait();
      }
      auto const resolvedResponse = co_await std::move(fut);
      if (resolvedResponse.fail()) {
        co_return resolvedResponse.combinedResult();
      }
      state->addKnownServer(leader);  // add server id to known list
    }
  }

  co_return TRI_ERROR_NO_ERROR;
}

/// @brief commit a transaction on a subordinate
Future<Result> commitTransaction(transaction::Methods& trx,
                                 transaction::MethodsApi api) {
  return commitAbortTransaction(trx, transaction::Status::COMMITTED, api);
}

/// @brief commit a transaction on a subordinate
Future<Result> abortTransaction(transaction::Methods& trx,
                                transaction::MethodsApi api) {
  return commitAbortTransaction(trx, transaction::Status::ABORTED, api);
}

/// @brief set the transaction ID header
template<typename MapT>
void addTransactionHeader(transaction::Methods const& trx,
                          ServerID const& server, MapT& headers) {
  TransactionState& state = *trx.state();
  TRI_ASSERT(state.isRunningInCluster());
  if (!ClusterTrxMethods::isElCheapo(trx)) {
    return;  // no need
  }
  TransactionId tidPlus = state.id().child();
  TRI_ASSERT(!tidPlus.isLegacyTransactionId());
  TRI_ASSERT(!state.hasHint(transaction::Hints::Hint::SINGLE_OPERATION));

  bool addBegin = !state.knowsServer(server);
  if (addBegin) {
    if (state.isCoordinator() &&
        state.hasHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL)) {
      return;  // do not add header to servers without a snippet
    }
    TRI_ASSERT(state.hasHint(transaction::Hints::Hint::GLOBAL_MANAGED) ||
               state.id().isLeaderTransactionId());
    auto builder = ThreadLocalBuilderLeaser::lease();
    ::buildTransactionBody(state, server, *builder);
    headers.try_emplace(StaticStrings::TransactionBody, builder->toJson());
    headers.try_emplace(arangodb::StaticStrings::TransactionId,
                        std::to_string(tidPlus.id()).append(" begin"));
    state.addKnownServer(server);  // remember server
  } else {
    headers.try_emplace(arangodb::StaticStrings::TransactionId,
                        std::to_string(tidPlus.id()));
  }
}
template void addTransactionHeader<std::map<std::string, std::string>>(
    transaction::Methods const&, ServerID const&,
    std::map<std::string, std::string>&);
template void
addTransactionHeader<std::unordered_map<std::string, std::string>>(
    transaction::Methods const&, ServerID const&,
    std::unordered_map<std::string, std::string>&);

/// @brief add transaction ID header for setting up AQL snippets
template<typename MapT>
void addAQLTransactionHeader(transaction::Methods const& trx,
                             ServerID const& server, MapT& headers) {
  TransactionState& state = *trx.state();
  TRI_ASSERT(state.isCoordinator());
  if (!ClusterTrxMethods::isElCheapo(trx)) {
    return;
  }

  TRI_ASSERT(!server.starts_with("server:"));

  std::string value = std::to_string(state.id().child().id());
  bool const addBegin = !state.knowsServer(server);
  if (addBegin) {
    if (state.hasHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL)) {
      value.append(" aql");  // This is a single AQL query
    } else if (state.hasHint(transaction::Hints::Hint::GLOBAL_MANAGED)) {
      auto builder = ThreadLocalBuilderLeaser::lease();
      ::buildTransactionBody(state, server, *builder);
      headers.try_emplace(StaticStrings::TransactionBody, builder->toJson());
      value.append(" begin");  // part of a managed transaction
    } else {
      TRI_ASSERT(false);
    }
    state.addKnownServer(server);  // remember server
  } else if (state.hasHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL)) {
    // this case cannot occur for a top-level AQL query,
    // simon: however it might occur when UDF functions uses
    // db._query(...) in which case we can get here
    bool canHaveUDF = trx.transactionContext()->isV8Context();
    TRI_ASSERT(canHaveUDF);
    if (!canHaveUDF) {
      THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL,
                                     "illegal AQL transaction state");
    }
  }
  headers.try_emplace(arangodb::StaticStrings::TransactionId, std::move(value));
}

template void addAQLTransactionHeader<std::map<std::string, std::string>>(
    transaction::Methods const&, ServerID const&,
    std::map<std::string, std::string>&);

bool isElCheapo(transaction::Methods const& trx) {
  return isElCheapo(*trx.state());
}

bool isElCheapo(TransactionState const& state) {
  return !state.id().isLegacyTransactionId() &&
         (state.hasHint(transaction::Hints::Hint::GLOBAL_MANAGED) ||
          state.hasHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL));
}

}  // namespace arangodb::ClusterTrxMethods
