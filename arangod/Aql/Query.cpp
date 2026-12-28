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

#include "Query.h"
#include <velocypack/Builder.h>
#include <velocypack/SharedSlice.h>
#include <unordered_map>

#include "Activities/RegistryGlobalVariable.h"

#include "ApplicationFeatures/ApplicationServer.h"
#include "Aql/AqlCallList.h"
#include "Aql/AqlCallStack.h"
#include "Aql/AqlItemBlock.h"
#include "Aql/AqlTransaction.h"
#include "Aql/Ast.h"
#include "Aql/Collection.h"
#include "Aql/ExecutionBlock.h"
#include "Aql/ExecutionEngine.h"
#include "Aql/Condition.h"
#include "Aql/ExecutionNode/CalculationNode.h"
#include "Aql/ExecutionNode/CollectionAccessingNode.h"
#include "Aql/ExecutionNode/DocumentProducingNode.h"
#include "Aql/ExecutionNode/IndexNode.h"
#include "Aql/ExecutionNode/LimitNode.h"
#include "Aql/ExecutionNode/GraphNode.h"
#include "Aql/ExecutionPlan.h"
#include "Aql/Expression.h"
#include "Aql/Optimizer.h"
#include "Aql/Variable.h"
#include "Basics/AttributeNameParser.h"
#include "Indexes/Index.h"
#include "Aql/Parser/Parser.h"
#include "Aql/ProfileLevel.h"
#include "Aql/QueryActivity.h"
#include "Aql/QueryCache.h"
#include "Aql/QueryExecutionState.h"
#include "Aql/QueryInfoLoggerFeature.h"
#include "Aql/QueryList.h"
#include "Aql/QueryPlanCache.h"
#include "Aql/QueryProfile.h"
#include "Aql/QueryRegistry.h"
#include "Aql/SharedQueryState.h"
#include "Aql/Timing.h"
#include "Assertions/Assert.h"
#include "Async/async.h"
#include "Async/SuspensionCounter.h"
#include "Auth/Common.h"
#include "Basics/Exceptions.h"
#include "Basics/ResourceUsage.h"
#include "Basics/ScopeGuard.h"
#include "Basics/VelocyPackHelper.h"
#include "Basics/conversions.h"
#include "Basics/fasthash.h"
#include "Basics/system-functions.h"
#include "Cluster/ServerState.h"
#include "Graph/Graph.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "Network/Methods.h"
#include "Network/NetworkFeature.h"
#include "Network/Utils.h"
#include "Random/RandomGenerator.h"
#include "RestServer/ApiRecordingFeature.h"
#include "RestServer/AqlFeature.h"
#include "RestServer/QueryRegistryFeature.h"
#include "StorageEngine/TransactionCollection.h"
#include "StorageEngine/TransactionState.h"
#include "Transaction/Manager.h"
#include "Transaction/ManagerFeature.h"
#include "Transaction/StandaloneContext.h"
#include "Utils/CollectionNameResolver.h"
#include "Utils/ExecContext.h"
#include "Utils/Events.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/ticks.h"
#include "VocBase/vocbase.h"

#include <absl/strings/ascii.h>
#include <absl/strings/numbers.h>
#include <absl/strings/str_cat.h>
#include <velocypack/Dumper.h>
#include <velocypack/Iterator.h>
#include <velocypack/Sink.h>

#include <algorithm>
#include <optional>

using namespace arangodb;
using namespace arangodb::aql;
using namespace arangodb::basics;

namespace {
AqlCallStack const defaultStack{AqlCallList{AqlCall{}}};

constexpr std::string_view fullcountTrue("fullcount:true");
constexpr std::string_view fullcountFalse("fullcount:false");
constexpr std::string_view countTrue("count:true");
constexpr std::string_view countFalse("count:false");

std::string accessedCollectionNames(Collections const& collections,
                                    bool writes) {
  std::string names;
  collections.visit([&](std::string const& name, Collection& collection) {
    // numeric ids duplicate collections that are also listed by name
    if (name.empty() || (name.front() >= '0' && name.front() <= '9')) {
      return true;
    }
    if (AccessMode::isWriteOrExclusive(collection.accessType()) == writes) {
      absl::StrAppend(&names, names.empty() ? "'" : ", '", name, "'");
    }
    return true;
  });
  return names;
}

std::string dataSourceNames(
    std::unordered_map<std::string, std::string> const& dataSources) {
  std::string names;
  for (auto const& [guid, name] : dataSources) {
    absl::StrAppend(&names, names.empty() ? "'" : ", '", name, "'");
  }
  return names;
}

std::string streamingTransactionField(transaction::Context const& context) {
  if (!context.isStreaming()) {
    return {};
  }
  return absl::StrCat(", transaction ", context.generateId().id());
}

bool logsDataAccess(QueryString const& queryString,
                    QueryOptions const& options) {
  return !queryString.empty() && !options.skipAudit &&
         ServerState::instance()->isSingleServerOrCoordinator();
}
}  // namespace

/// @brief internal constructor, Used to construct a full query or a
/// ClusterQuery
Query::Query(QueryId id, std::shared_ptr<transaction::Context> ctx,
             QueryString queryString,
             std::shared_ptr<VPackBuilder> bindParameters, QueryOptions options,
             std::shared_ptr<SharedQueryState> sharedState)
    : QueryContext(ctx->vocbase(), ctx->operationOrigin(), id),
      _itemBlockManager(*_resourceMonitor),
      _queryString(std::move(queryString)),
      _transactionContext(std::move(ctx)),
      _sharedState(std::move(sharedState)),
      _bindParameters(*_resourceMonitor, bindParameters),
      _queryOptions(std::move(options)),
      _trx(nullptr),
      _startTime(currentSteadyClockValue()),
      _endTime(0.0),
      _resultMemoryUsage(0),
      _planMemoryUsage(0),
      _queryHash(kDontCache),
      _shutdownState(ShutdownState::None),
      _executionPhase(ExecutionPhase::INITIALIZE),
      _result(std::nullopt),
      _queryHashCalculated(false),
      _registeredQueryInTrx(false),
      _allowDirtyReads(false),
      _queryKilled(false) {
  if (!_transactionContext) {
    THROW_ARANGO_EXCEPTION_MESSAGE(
        TRI_ERROR_INTERNAL, "failed to create query transaction context");
  }

  ProfileLevel level = _queryOptions.profile;
  if (level >= ProfileLevel::TraceOne) {
    LOG_TOPIC("22a70", INFO, Logger::QUERIES)
        << elapsedSince(_startTime)
        << " Query::Query queryString: " << _queryString
        << " this: " << (uintptr_t)this;
  } else {
    LOG_TOPIC("11160", DEBUG, Logger::QUERIES)
        << elapsedSince(_startTime)
        << " Query::Query queryString: " << _queryString
        << " this: " << (uintptr_t)this;
  }

  if (bindParameters != nullptr && !bindParameters->isEmpty() &&
      !bindParameters->slice().isNone()) {
    if (level >= ProfileLevel::TraceOne) {
      LOG_TOPIC("8c9fc", INFO, Logger::QUERIES)
          << "bindParameters: " << bindParameters->slice().toJson();
    } else {
      LOG_TOPIC("16a3f", DEBUG, Logger::QUERIES)
          << "bindParameters: " << bindParameters->slice().toJson();
    }
  }

  if (level >= ProfileLevel::TraceOne) {
    VPackBuilder b;
    _queryOptions.toVelocyPack(b, /*disableOptimizerRules*/ false);
    LOG_TOPIC("8979d", INFO, Logger::QUERIES) << "options: " << b.toJson();
  }

  // set memory limit for query
  _resourceMonitor->memoryLimit(_queryOptions.memoryLimit);
  _warnings.updateFromOptions(_queryOptions);

  // keep the factor the query started with
  if (auto const* list = vocbase().queryList(); list != nullptr) {
    _queryOptions.misestimateFactor = list->misestimateFactor();
  }

  // store name of user that started the query, plus the full ExecContext
  // for the maintainer-mode identity assertion in the execution entry
  // points
  _user = ExecContext::current().user();
  _execContext = ExecContext::currentAsShared();

  _activity = activities::make<aql::query_activity::AqlQueryActivity>(
      query_activity::AqlQueryActivityData{
          .id = id,                              //
          .startTime = _startTime,               //
          .database = _vocbase.name(),           //
          .user = _user,                         //
          .queryString = _queryString.string(),  //
          .options = std::invoke([&options]() -> velocypack::SharedSlice {
            auto builder = VPackBuilder();
            options.toVelocyPack(builder, true);
            return builder.sharedSlice();
          }),
          .bindParameters =
              std::invoke([this]() -> std::optional<velocypack::SharedSlice> {
                if (_bindParameters.builder() != nullptr) {
                  return _bindParameters.builder()->sharedSlice();
                } else {
                  return std::nullopt;
                }
              })});
}

/// Used to construct a full query. the constructor is protected to ensure
/// that call sites only create Query objects using the `create` factory
/// method
Query::Query(std::shared_ptr<transaction::Context> ctx, QueryString queryString,
             std::shared_ptr<VPackBuilder> bindParameters, QueryOptions options,
             Scheduler* scheduler)
    : Query(0, ctx, std::move(queryString), std::move(bindParameters),
            std::move(options),
            std::make_shared<SharedQueryState>(ctx->vocbase().server(),
                                               scheduler)) {}

Query::~Query() {
  TRI_ASSERT(!_isExecuting);
  if (!_planSliceCopy.isNone()) {
    _resourceMonitor->decreaseMemoryUsage(_planSliceCopy.byteSize());
  }
  // In the most derived class needs to explicitly call 'destroy()'
  // because otherwise we have potential data races on the vptr
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  TRI_ASSERT(_wasDestroyed);
#endif
}

void Query::destroy() {
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  TRI_ASSERT(!std::exchange(_wasDestroyed, true));
#endif

  unregisterQueryInTransactionState();
  TRI_ASSERT(!_registeredQueryInTrx);

  _resourceMonitor->decreaseMemoryUsage(_resultMemoryUsage);
  _resultMemoryUsage = 0;

  _resourceMonitor->decreaseMemoryUsage(_planMemoryUsage);
  _planMemoryUsage = 0;

  if (_queryOptions.profile >= ProfileLevel::TraceOne) {
    LOG_TOPIC("36a75", INFO, Logger::QUERIES)
        << elapsedSince(_startTime) << " Query::~Query queryString: "
        << " this: " << (uintptr_t)this;
  }

  if (killed()) {
    setResult({TRI_ERROR_QUERY_KILLED});
  } else {
    // we intentionally set an error here so that we don't accidentially
    // commit the query (again) when calling cleanupPlanAndEngine below.
    setResult({TRI_ERROR_INTERNAL});
  }

  // this will reset _trx, so _trx is invalid after here
  try {
    auto state = cleanupPlanAndEngine(/*sync*/ true);
    TRI_ASSERT(state != ExecutionState::WAITING);
  } catch (...) {
    // unfortunately we cannot do anything here, as we are in the destructor
  }

  _queryProfile.reset();

  unregisterSnippets();

  _snippets.clear();  // simon: must be before plan
  _plans.clear();     // simon: must be before AST
  _ast.reset();

  LOG_TOPIC("f5cee", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime) << " Query::~Query this: " << (uintptr_t)this;
}

/// @brief factory function for creating a query. this must be used to
/// ensure that Query objects are always created using shared_ptrs.
/// Actually, this should really be a method of the `AqlFeature`, but
/// we do not revisit all call sites and ensure that we have access
/// to the `AqlFeature` now. So this cleanup is for a later
/// day. Therefore, we use the `server()` functionality in the
/// `TRI_vocbase_t` in the `transaction::Context` to get access to the
/// `AqlFeature` for now. Over time, one should have access to the
/// `AqlFeature` to create a new `Query` object, but we are not there
/// yet. If you use AQL queries from within C++ code in the future,
/// do not use this method, rather use `AqlFeature::createQuery`. Of
/// course, you need to make sure to have access to the AqlFeature
/// for this.
std::shared_ptr<Query> Query::create(
    std::shared_ptr<transaction::Context> ctx, QueryString queryString,
    std::shared_ptr<velocypack::Builder> bindParameters, QueryOptions options,
    Scheduler* scheduler) {
  AqlFeature& aqlFeature = ctx->vocbase().server().getFeature<AqlFeature>();
  return aqlFeature.createQuery(std::move(ctx), std::move(queryString),
                                std::move(bindParameters), std::move(options),
                                scheduler);
}

/// @brief return the user that started the query
std::string const& Query::user() const { return _user; }

double Query::getLockTimeout() const noexcept {
  return _queryOptions.transactionOptions.lockTimeout;
}

void Query::setLockTimeout(double timeout) noexcept {
  _queryOptions.transactionOptions.lockTimeout = timeout;
}

bool Query::killed() const {
  return (std::numeric_limits<double>::epsilon() < _queryOptions.maxRuntime &&
          _queryOptions.maxRuntime < elapsedSince(_startTime)) ||
         _queryKilled.load(std::memory_order_acquire);
}

/// @brief set the query to killed
void Query::kill() {
  auto const wasKilled = _queryKilled.exchange(true, std::memory_order_acq_rel);
  TRI_IF_FAILURE("Query::killDuringSuspendedPrepare") {
    _queryKilled.notify_one();
  }
  if (!wasKilled) {
    if (ServerState::instance()->isCoordinator()) {
      setResult({TRI_ERROR_QUERY_KILLED});
      cleanupPlanAndEngine(/*sync*/ false);
    } else {
      _shutdownState.store(ShutdownState::Done, std::memory_order_relaxed);
      TRI_IF_FAILURE("Query::killDuringSuspendedPrepare") {
        // this failure point makes the corresponding test work in single
        // server, though the actual bug could only occur in a cluster
        // setting.
        _shutdownState.notify_one();
      }
    }
  }
}

void Query::setKillFlag() {
  _queryKilled.store(true, std::memory_order_release);
}

/// @brief the query's transaction id. returns 0 if no transaction
/// has been assigned to the query yet. use this only for informational
/// purposes
TransactionId Query::transactionId() const noexcept {
  if (_trx == nullptr) {
    // no transaction yet. simply return 0
    return TransactionId{0};
  }
  return _trx->tid();
}

/// @brief return the start time of the query (steady clock value)
double Query::startTime() const noexcept { return _startTime; }

double Query::queryTime() const noexcept {
  // should only be called once _endTime has been set
  TRI_ASSERT(_endTime > 0.0);
  return _endTime - _startTime;
}

double Query::executionTime() const noexcept {
  // This can return 0 if the query never entered execution phase
  TRI_ASSERT((_startExecutionTime == 0) == (_endExecutionTime == 0.0));
  return _endExecutionTime - _startExecutionTime;
}

void Query::ensureEndTime() noexcept {
  if (_endTime == 0.0) {
    _endTime = currentSteadyClockValue();
    TRI_ASSERT(_endTime > 0.0);
  }
}

bool Query::tryLoadPlanFromCache() {
  if (_queryOptions.usePlanCache) {
    if (!canUsePlanCache()) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_QUERY_NOT_ELIGIBLE_FOR_PLAN_CACHING);
    }
    // construct plan cache key
    TRI_ASSERT(!_planCacheKey.has_value());
    _planCacheKey.emplace(_vocbase.queryPlanCache().createCacheKey(
        _queryString, bindParametersAsBuilder(), _queryOptions));

    // look up query in query plan cache
    auto cacheEntry = _vocbase.queryPlanCache().lookup(*_planCacheKey);
    if (cacheEntry != nullptr) {
      // entry found in plan cache

      auto hasPermissions = std::invoke([&] {
        // check if the current user has permissions on all the collections
        ExecContext const& exec = ExecContext::current();

        for (auto const& dataSource : cacheEntry->dataSources) {
          if (exec.canUseCollection(_vocbase.name(), dataSource.second.name,
                                    dataSource.second.level)
                  .fail()) {
            // cannot use query cache result because of permissions
            return false;
          }
        }

        return true;
      });

      if (!hasPermissions) {
        return false;
      }

      _resourceMonitor->increaseMemoryUsage(
          cacheEntry->serializedPlan.byteSize());
      _planSliceCopy = cacheEntry->serializedPlan;
      _isCached = true;

      return true;
    }
  }
  return false;
}

async<void> Query::prepareQuery() {
  try {
    if (tryLoadPlanFromCache()) {
      auto const querySlice = _planSliceCopy.slice();
      auto const collections = querySlice.get("collections");
      auto const variables = querySlice.get("variables");
      auto const views = querySlice.get("views");
      _executedPlan = _planSliceCopy;
      prepareFromVelocyPackWithoutInstantiate(querySlice, collections, views,
                                              variables);
      co_await instantiatePlan(querySlice);

      TRI_ASSERT(!_plans.empty());

      auto& plan = _plans.front();
      plan->findVarUsage();
      plan->findCollectionAccessVariables();
      plan->prepareTraversalOptions();
      enterState(QueryExecutionState::ValueType::EXECUTION);
      logDataAccessAtStart();

      co_return;
    }

    std::unique_ptr<ExecutionPlan> plan;
    init(/*createProfile*/ true);

    enterState(QueryExecutionState::ValueType::PARSING);

    plan = preparePlan();

    TRI_ASSERT(plan != nullptr);

    TRI_ASSERT(_trx != nullptr);
    TRI_ASSERT(_trx->status() == transaction::Status::RUNNING);

    {
      unsigned flags = ExecutionPlan::buildSerializationFlags(
          /*verbosePlans*/ false, /*explainInternals*/ true,
          /*explainRegisters*/ false);

      velocypack::Builder serialized;
      plan->toVelocyPack(
          serialized, flags,
          buildSerializeQueryDataCallback({.includeNumericIds = true,
                                           .includeViews = false,
                                           .includeViewsSeparately = true}));
      _executedPlan = serialized.sharedSlice();
      _activity->setPlanSlice(_executedPlan);
    }

    // keep serialized copy of unchanged plan to include in query profile
    // necessary because instantiate / execution replace vars and blocks
    bool const keepPlan =
        _queryOptions.profile >= ProfileLevel::Blocks &&
        ServerState::isSingleServerOrCoordinator(_trx->state()->serverRole());
    if (keepPlan) {
      unsigned flags = ExecutionPlan::buildSerializationFlags(
          /*verbose*/ false, /*includeInternals*/ false,
          /*explainRegisters*/ false);
      try {
        auto b = velocypack::Builder();
        plan->toVelocyPack(
            b, flags,
            buildSerializeQueryDataCallback({.includeNumericIds = false,
                                             .includeViews = true,
                                             .includeViewsSeparately = false}));
        _planSliceCopy = std::move(b).sharedSlice();

        TRI_IF_FAILURE("Query::serializePlans1") {
          THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
        }
        _resourceMonitor->increaseMemoryUsage(_planSliceCopy.byteSize());
      } catch (std::exception const& ex) {
        // must clear _planSliceCopy here so that the destructor of
        // Query doesn't subtract the memory used by _planSliceCopy
        // without us having it tracked properly here.
        _planSliceCopy = {};
        LOG_TOPIC("006c7", ERR, Logger::QUERIES)
            << "unable to convert execution plan to vpack: " << ex.what();
        throw;
      }

      TRI_IF_FAILURE("Query::serializePlans2") {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
      }
    }

    enterState(QueryExecutionState::ValueType::PHYSICAL_INSTANTIATION);

    // simon: assumption is _queryString is empty for DBServer snippets
    bool const planRegisters = !_queryString.empty();
    co_await ExecutionEngine::instantiateFromPlan(*this, *plan, planRegisters);

    _plans.push_back(std::move(plan));

    if (_snippets.size() > 1) {  // register coordinator snippets
      TRI_ASSERT(_trx->state()->isCoordinator());
      QueryRegistry* registry = QueryRegistryFeature::registry();
      if (!registry) {
        THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_SHUTTING_DOWN,
                                       "query registry not available");
      }
      registry->registerSnippets(_snippets);
    }

    if (_queryProfile) {
      _queryProfile->registerInQueryList();
    }
    registerQueryInTransactionState();

    // suspend during prepare, but after register in query list: the latter
    // is necessary so the query can be seen and killed by the test
    TRI_IF_FAILURE("Query::killDuringSuspendedPrepare") {
      // While the failure point is active, other background queries might
      // be running that are not initiated by the test (e.g. loadFromDB in
      // the user manager). If this happens, suspending the coroutine here
      // (by awaiting scheduler->yield) will make that query run into an
      // assertion: prepare query is not allowed to suspend when called
      // synchronously.
      if (_queryApiSynchronicity == QueryApiSynchronicity::Asynchronous) {
        using namespace std::chrono_literals;
        auto* const scheduler = SchedulerFeature::SCHEDULER;

        // switch threads, let the original one suspend
        co_await scheduler->yield();
        // now wait for the query to be killed, and the cleanup to finally
        // trigger a wakeup
        _queryKilled.wait(false);                        // false -> true
        _shutdownState.wait(ShutdownState::None);        // None -> InProgress
        _shutdownState.wait(ShutdownState::InProgress);  // InProgress -> Done
        TRI_ASSERT(_shutdownState == ShutdownState::Done);
        // Right after the shutdown state is set to Done, the wakeup
        // follows. Give it a while, then continue.
        std::this_thread::sleep_for(1ms);
      }
    }

    enterState(QueryExecutionState::ValueType::EXECUTION);
    logDataAccessAtStart();
  } catch (Exception const& ex) {
    setResult({ex.code(), ex.what()});
    throw;
  } catch (std::bad_alloc const&) {
    setResult({TRI_ERROR_OUT_OF_MEMORY});
    throw;
  } catch (std::exception const& ex) {
    setResult({TRI_ERROR_INTERNAL, ex.what()});
    throw;
  }
}

void Query::storePlanInCache(ExecutionPlan& plan) {
  plan.planRegisters(ExplainRegisterPlan::No);

  TRI_ASSERT(_planCacheKey.has_value());
  // TODO: verify these options
  unsigned flags = ExecutionPlan::buildSerializationFlags(
      /*verbosePlans*/ true, /*explainInternals*/ true,
      /*explainRegisters*/ false);

  velocypack::Builder serialized;
  // Note that in this serialization it is crucial to include the numeric
  // ids, otherwise the Plan can not be instantiated correctly, when this
  // plan comes back from the query plan cache!
  plan.toVelocyPack(
      serialized, flags,
      buildSerializeQueryDataCallback({.includeNumericIds = true,
                                       .includeViews = false,
                                       .includeViewsSeparately = true}));

  auto dataSources = std::invoke([&]() {
    std::unordered_map<std::string, QueryPlanCache::DataSourceEntry>
        dataSources;
    // add views
    for (auto const& it : _queryDataSources) {
      dataSources.try_emplace(it.first, QueryPlanCache::DataSourceEntry{
                                            it.second, AccessLevel::Read});
    }
    // collect transaction DataSources
    _trx->state()->allCollections(
        [&dataSources](TransactionCollection& trxCollection) -> bool {
          auto const& c = trxCollection.collection();
          AccessLevel level =
              trxCollection.accessType() == AccessMode::Type::READ
                  ? AccessLevel::Read
                  : AccessLevel::WriteData;
          dataSources.try_emplace(
              c->guid(), QueryPlanCache::DataSourceEntry{c->name(), level});
          return true;  // continue traversal
        });
    return dataSources;
  });

  // store plan in query plan cache for future queries
  std::ignore = _vocbase.queryPlanCache().store(
      std::move(*_planCacheKey), std::move(dataSources),
      std::move(serialized).sharedSlice());
  _planCacheKey.reset();
}

/// @brief prepare an AQL query, this is a preparation for execute, but
/// execute calls it internally. The purpose of this separate method is
/// to be able to only prepare a query from VelocyPack and then store it in the
/// QueryRegistry.
std::unique_ptr<ExecutionPlan> Query::preparePlan() {
  TRI_ASSERT(!_queryString.empty());
  LOG_TOPIC("9625e", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime) << " Query::prepare"
      << " this: " << (uintptr_t)this;

  TRI_ASSERT(_ast != nullptr);
  Parser parser(*this, &_warnings, *_ast, _queryString);
  parser.parse();

  // any usage of one of the following features make the query ineligible
  // for query plan caching (at least for now):
  if (_queryOptions.optimizePlanForCaching &&
      (_ast->containsUpsertNode() ||
       _ast->containsAttributeNameValueBindParameters() ||
       _ast->containsCollectionNameValueBindParameters() ||
       _ast->containsGraphNameValueBindParameters() ||
       _ast->containsTraversalDepthValueBindParameters() ||
       _ast->containsUpsertLookupValueBindParameters() || !_warnings.empty())) {
    THROW_ARANGO_EXCEPTION(TRI_ERROR_QUERY_NOT_ELIGIBLE_FOR_PLAN_CACHING);
  }

  // put in collection and attribute name bind parameters (e.g. @@collection
  // or doc.@attr).
  _ast->injectBindParametersFirstStage(_bindParameters, this->resolver());

  _ast->injectBindParametersSecondStage(_bindParameters);

  _ast->addGraphNodeImplicitVertexCollections(this->resolver());

  if (_ast->containsUpsertNode()) {
    // UPSERTs and intermediate commits do not play nice together, because
    // the intermediate commit invalidates the read-own-write iterator
    // required by the subquery. Setting intermediateCommitSize and
    // intermediateCommitCount to UINT64_MAX allows us to effectively
    // disable intermediate commits.
    _queryOptions.transactionOptions.intermediateCommitSize = UINT64_MAX;
    _queryOptions.transactionOptions.intermediateCommitCount = UINT64_MAX;
  }

  TRI_ASSERT(_trx == nullptr);
  // needs to be created after the AST collected all collections
  std::unordered_set<std::string> inaccessibleCollections;
#ifdef USE_ENTERPRISE
  if (_queryOptions.transactionOptions.skipInaccessibleCollections) {
    inaccessibleCollections = _queryOptions.inaccessibleCollections;
  }
#endif

  // create the transaction object
  _trx = AqlTransaction::create(_transactionContext, _collections,
                                _queryOptions.transactionOptions,
                                std::move(inaccessibleCollections));

  _trx->addHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL);  // only used on
                                                               // toplevel

  // We need to preserve the information about dirty reads, since the
  // transaction who knows might be gone before we have produced the
  // result:
  _allowDirtyReads = _trx->state()->options().allowDirtyReads;

  // As soon as we start to instantiate the plan we have to clean it
  // up before killing the unique_ptr

  // we have an AST, optimize the ast
  enterState(QueryExecutionState::ValueType::AST_OPTIMIZATION);

  _ast->validateAndOptimize(*_trx, {.optimizeNonCacheable = true});

  enterState(QueryExecutionState::ValueType::LOADING_COLLECTIONS);

  Result res = _trx->begin();

  if (!res.ok()) {
    THROW_ARANGO_EXCEPTION(res);
  }
  TRI_ASSERT(_trx->status() == transaction::Status::RUNNING);

  enterState(QueryExecutionState::ValueType::PLAN_INSTANTIATION);

  auto plan = ExecutionPlan::instantiateFromAst(_ast.get(), true);

  TRI_ASSERT(plan != nullptr);
  injectVertexCollectionIntoGraphNodes(*plan);

  // Run the query optimizer:
  enterState(QueryExecutionState::ValueType::PLAN_OPTIMIZATION);
  Optimizer opt(*_resourceMonitor, _queryOptions.maxNumberOfPlans);
  // get enabled/disabled rules
  opt.createPlans(std::move(plan), _queryOptions);
  // Now plan and all derived plans belong to the optimizer
  plan = opt.stealBest();  // Now we own the best one again

  TRI_ASSERT(plan != nullptr);

  // validate that all bind parameters are in use
  _bindParameters.validateAllUsed();

  plan->findVarUsage();

  if (_planCacheKey.has_value()) {
    TRI_ASSERT(_queryOptions.optimizePlanForCaching &&
               _queryOptions.usePlanCache);

    // if query parsing/optimization produces warnings. we must disable
    // query plan caching. additionally, if the query contains a
    // REMOTE_SINGLE/REMOTE_MULTIPLE node, we must also disable caching,
    // because these node types do not have constructors for being created
    // from serialized velocypack input
    bool canCachePlan = _warnings.empty() &&
                        !plan->contains(ExecutionNode::REMOTE_SINGLE) &&
                        !plan->contains(ExecutionNode::REMOTE_MULTIPLE);

    if (canCachePlan) {
      // store result plan in query plan cache
      storePlanInCache(*plan);
    } else {
      // do not store plan in cache
      _planCacheKey.reset();
    }
  }

  return plan;
}

namespace {
// TODO With a few more changes i.a. to the streaming cursor, we should be
// able
//      to move the WAITING/coro glue code into the engine instead.
//      At some point we should be able to get rid of any connection
//      between the RestHandler and the SharedQueryState, and move the
//      SuspensionCounter from the RestHandler into the query.
auto engineExecuteToCoro = [](SuspensionCounter& suspensionCounter,
                              auto&& engineExecute) {
  // Note that the function frame does not (generally) live as long as the
  // coroutine returned by it, so it's not safe to refer to any local
  // variables or parameters by reference, unless they are references (to
  // something with an appropriate lifetime).
  using ReturnType =
      std::optional<std::tuple<ExecutorState, SharedAqlItemBlockPtr>>;

  return waitingFunToCoro(suspensionCounter, [&]() -> ReturnType {
    auto&& [state, skipped, block] = engineExecute();
    // The default call asks for No skips.
    TRI_ASSERT(skipped.nothingSkipped());
    switch (state) {
      case ExecutionState::WAITING:
        return std::nullopt;
      case ExecutionState::HASMORE:
        return ReturnType{std::in_place, ExecutorState::HASMORE,
                          std::move(block)};
      case ExecutionState::DONE:
        return ReturnType{std::in_place, ExecutorState::DONE, std::move(block)};
      default:
        ADB_PROD_CRASH() << "Invalid execution state " << state;
    }
  });
};
auto engineExecuteSync = [](std::shared_ptr<SharedQueryState> sharedState,
                            auto&& engineExecute)
    -> std::tuple<ExecutorState, SharedAqlItemBlockPtr> {
  while (true) {
    auto&& [state, skipped, block] = engineExecute();
    // The default call asks for No skips.
    TRI_ASSERT(skipped.nothingSkipped());
    switch (state) {
      case ExecutionState::WAITING: {
        sharedState->waitForAsyncWakeup();
        break;
      }
      case ExecutionState::HASMORE:
        return {ExecutorState::HASMORE, std::move(block)};
      case ExecutionState::DONE:
        return {ExecutorState::DONE, std::move(block)};
      default:
        ADB_PROD_CRASH() << "Invalid execution state " << state;
    }
  }
};

auto finalizeToCoro = [](SuspensionCounter& suspensionCounter,
                         auto&& finalize) {
  return waitingFunToCoro(
      suspensionCounter, [&]() -> std::optional<std::monostate> {
        auto state = finalize();
        switch (state) {
          case ExecutionState::DONE:
            return std::monostate{};
          case ExecutionState::WAITING:
            return std::nullopt;
          default:
            ADB_PROD_CRASH() << "invalid state returned by finalize: " << state;
        }
      });
};

auto finalizeSync = [](std::shared_ptr<SharedQueryState> sharedState,
                       auto&& finalize) {
  while (finalize() == ExecutionState::WAITING) {
    sharedState->waitForAsyncWakeup();
  }
};

};  // namespace

/// @brief execute an AQL query
futures::Future<futures::Unit> Query::execute(
    QueryResult& queryResult, SuspensionCounter* suspensionCounter) {
  TRI_ASSERT((suspensionCounter == nullptr) ==
             (_queryApiSynchronicity == QueryApiSynchronicity::Synchronous));
  LOG_TOPIC("e8ed7", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime) << " Query::execute"
      << " this: " << (uintptr_t)this;

#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  // the query must execute under the same identity it was created with; a
  // mismatch means some spawn path failed to propagate the ExecContext
  if (_execContext != nullptr) {
    TRI_ASSERT(ExecContext::current().user() == _execContext->user());
  }
#endif

  try {
    if (killed()) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_QUERY_KILLED);
    }

    bool useQueryCache = canUseResultsCache();
    switch (_executionPhase) {
      case ExecutionPhase::INITIALIZE: {
        if (useQueryCache) {
          // check the query cache for an existing result
          auto cacheEntry = QueryCache::instance()->lookup(
              &_vocbase, hash(), _queryString, bindParametersAsBuilder());

          if (cacheEntry != nullptr) {
            if (cacheEntry->currentUserHasPermissions()) {
              // we don't have yet a transaction when we're here, so let's
              // create a mimimal context to build the result
              queryResult.context = transaction::StandaloneContext::create(
                  _vocbase, operationOrigin());
              TRI_ASSERT(cacheEntry->_queryResult != nullptr);
              queryResult.data = cacheEntry->_queryResult;
              queryResult.extra = cacheEntry->_stats;
              queryResult.cached = true;
              _isCached = true;
              LOG_SECURITY_IF("b31d6", DEBUG, Logger::QUERIES,
                              LogSecurity::DataAccess,
                              logsDataAccess(_queryString, _queryOptions))
                  << "dml: read-only AQL query answered from cache, query "
                  << _queryId << streamingTransactionField(*_transactionContext)
                  << ", database '" << _vocbase.name() << "', reading ["
                  << dataSourceNames(cacheEntry->_dataSources) << "]";
              // Note: cached queries were never done with dirty reads,
              // so we can always hand out the result here without extra
              // HTTP header.
              co_return;
            }
            // if no permissions, fall through to regular querying
          }
        }

        // will throw if it fails
        if (!_ast) {  // simon: hack for AQL_EXECUTEJSON
          auto prepareFut = prepareQuery();
          if (_queryApiSynchronicity == QueryApiSynchronicity::Synchronous) {
            // make sure we don't suspend with a synchronous api; the caller
            // will rely upon suspends happening only due to WAITING.
#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
            // the ifdef is necessary, because we have is_ready only in
            // maintainer mode.
            TRI_ASSERT(prepareFut.is_ready());
#endif
          }
          co_await std::move(prepareFut);
        }

        logAtStart();
        if (_planCacheKey.has_value()) {
          queryResult.planCacheKey = _planCacheKey->hash();
        }
        // NOTE: If the options have a shorter lifetime than the builder, it
        // gets invalid (at least set() and close() are broken).
        queryResult.data = std::make_shared<VPackBuilder>(&vpackOptions());

        // reserve some space in Builder to avoid frequent reallocs
        queryResult.data->reserve(16 * 1024);
        queryResult.data->openArray(/*unindexed*/ true);

        _executionPhase = ExecutionPhase::EXECUTE;
        trackExecutionStart();

#ifdef ARANGODB_ENABLE_FAILURE_TESTS
        while (TRI_ShouldFailDebugging("Query::delayingExecutionPhase")) {
          std::this_thread::yield();
        }
#endif
      }
        [[fallthrough]];
      case ExecutionPhase::EXECUTE: {
        TRI_ASSERT(queryResult.data != nullptr);
        TRI_ASSERT(queryResult.data->isOpenArray());
        TRI_ASSERT(_trx != nullptr) << "id=" << id();
        TRI_ASSERT(_trx != nullptr);
        // We should do this only once

        if (useQueryCache && (isModificationQuery() || !_warnings.empty() ||
                              !_ast->root()->isCacheable())) {
          useQueryCache = false;
        }

        ExecutionEngine* engine = this->rootEngine();
        TRI_ASSERT(engine != nullptr);

        // this is the RegisterId our results can be found in
        RegisterId const resultRegister = engine->resultRegister();

        // We loop as long as we are having ExecState::DONE returned
        // WAITING is handled inside the loop, and can't escape from this
        // function; instead, we suspend the coroutine.
        // In case of HASMORE we loop
        while (true) {
          auto state = ExecutorState{};
          auto block = SharedAqlItemBlockPtr{};
          switch (_queryApiSynchronicity) {
            case QueryApiSynchronicity::Asynchronous: {
              std::tie(state, block) = co_await engineExecuteToCoro(
                  *suspensionCounter,
                  [&engine] { return engine->execute(::defaultStack); });
              break;
            }
            case QueryApiSynchronicity::Synchronous: {
              std::tie(state, block) = engineExecuteSync(
                  sharedState(),
                  [&engine] { return engine->execute(::defaultStack); });
              break;
            }
          }

          // block == nullptr => state == DONE
          if (block == nullptr) {
            TRI_ASSERT(state == ExecutorState::DONE);
            break;
          }

          if (!_queryOptions.silent && resultRegister.isValid()) {
            // cache low-level pointer to avoid repeated shared-ptr-derefs
            TRI_ASSERT(queryResult.data != nullptr);
            auto& resultBuilder = *queryResult.data;
            size_t previousLength = resultBuilder.bufferRef().byteSize();
            auto& vpackOpts = vpackOptions();

            size_t const n = block->numRows();

            for (size_t i = 0; i < n; ++i) {
              AqlValue const& val = block->getValueReference(i, resultRegister);

              if (!val.isEmpty()) {
                val.toVelocyPack(&vpackOpts, resultBuilder,
                                 /*allowUnindexed*/ true);
              }
            }

            size_t newLength = resultBuilder.bufferRef().byteSize();
            TRI_ASSERT(newLength >= previousLength);
            size_t diff = newLength - previousLength;

            _resourceMonitor->increaseMemoryUsage(diff);
            _resultMemoryUsage += diff;
          }

          if (state == ExecutorState::DONE) {
            trackExecutionEnd();
            break;
          }
        }

        // must close result array here because it must be passed as a
        // closed array to the query cache
        queryResult.data->close();
        queryResult.allowDirtyReads = _allowDirtyReads;
        if (_planCacheKey.has_value()) {
          queryResult.planCacheKey = _planCacheKey->hash();
        }

        if (useQueryCache && !_allowDirtyReads && _warnings.empty()) {
          // Cannot cache dirty reads! Yes, the query cache is not used in
          // the cluster anyway, but we leave this condition in here for
          // a future in which the query cache could be used in the cluster!
          std::unordered_map<std::string, std::string> dataSources =
              _queryDataSources;

          _trx->state()->allCollections(  // collect transaction DataSources
              [&dataSources](TransactionCollection& trxCollection) -> bool {
                auto const& c = trxCollection.collection();
                dataSources.try_emplace(c->guid(), c->name());
                return true;  // continue traversal
              });

          // create a query cache entry for later storage
          _cacheEntry = std::make_unique<QueryCacheResultEntry>(
              hash(), _queryString, queryResult.data, bindParametersAsBuilder(),
              std::move(dataSources), _vocbase.name()  // query DataSources
          );
        }

        queryResult.context = _trx->transactionContext();
        _executionPhase = ExecutionPhase::FINALIZE;
      }

        [[fallthrough]];
      case ExecutionPhase::FINALIZE: {
        if (!queryResult.extra) {
          queryResult.extra = std::make_shared<VPackBuilder>();
        }

        // TODO Refactor finalize into a coroutine (that's aware of
        //      _queryApiSynchronicity) to get rid of this glue code.
        switch (_queryApiSynchronicity) {
          case QueryApiSynchronicity::Asynchronous: {
            co_await finalizeToCoro(*suspensionCounter, [this, &queryResult] {
              // will set warnings, stats, profile
              // and cleanup plan and engine
              return finalize(*queryResult.extra);
            });
            break;
          }
          case QueryApiSynchronicity::Synchronous: {
            finalizeSync(sharedState(), [this, &queryResult] {
              // will set warnings, stats, profile and cleanup plan and
              // engine
              return finalize(*queryResult.extra);
            });
            break;
          }
        }

        bool isCachingAllowed = !_transactionContext->isStreaming() ||
                                _trx->state()->isReadOnlyTransaction();
        if (_cacheEntry != nullptr && isCachingAllowed) {
          _cacheEntry->_stats = queryResult.extra;
          QueryCache::instance()->store(&_vocbase, std::move(_cacheEntry));
        }
        co_return;
      }
    }
    // We should not be able to get here
    TRI_ASSERT(false);
  } catch (Exception const& ex) {
    setResult({ex.code(), absl::StrCat("AQL: ", ex.message(),
                                       QueryExecutionState::toStringWithPrefix(
                                           _execState))});
    cleanupPlanAndEngine(/*sync*/ true);
    queryResult.reset(result());
  } catch (std::bad_alloc const&) {
    setResult(
        {TRI_ERROR_OUT_OF_MEMORY,
         absl::StrCat(TRI_errno_string(TRI_ERROR_OUT_OF_MEMORY),
                      QueryExecutionState::toStringWithPrefix(_execState))});
    cleanupPlanAndEngine(/*sync*/ true);
    queryResult.reset(result());
  } catch (std::exception const& ex) {
    setResult({TRI_ERROR_INTERNAL,
               absl::StrCat(ex.what(), QueryExecutionState::toStringWithPrefix(
                                           _execState))});
    cleanupPlanAndEngine(/*sync*/ true);
    queryResult.reset(result());
  }

  co_return;
}

/**
 * @brief Execute the query in a synchronous way, so if
 *        the query needs to wait (e.g. IO) this thread
 *        will be blocked.
 *
 * @param registry The query registry.
 *
 * @return The result of this query. The result is always complete
 */
QueryResult Query::executeSync() {
  _queryApiSynchronicity = QueryApiSynchronicity::Synchronous;

#ifdef ARANGODB_ENABLE_MAINTAINER_MODE
  // the query must execute under the same identity it was created with; a
  // mismatch means some spawn path failed to propagate the ExecContext
  if (_execContext != nullptr) {
    TRI_ASSERT(ExecContext::current().user() == _execContext->user());
  }
#endif

  auto ss = sharedState();
  TRI_ASSERT(ss != nullptr);

  QueryResult queryResult;
  auto future = execute(queryResult, nullptr);
  // Setting _queryApiSynchronizity to Synchronous promises a result that's
  // already ready.
  TRI_ASSERT(future.isReady());
  future.waitAndGet();

  return queryResult;
}

ExecutionState Query::finalize(velocypack::Builder& extras) {
  if (_queryProfile != nullptr &&
      _shutdownState.load(std::memory_order_relaxed) == ShutdownState::None) {
    // the following call removes the query from the list of currently
    // running queries. so whoever fetches that list will not see a Query
    // that is about to shut down/be destroyed
    _queryProfile->unregisterFromQueryList();
  }

  auto state = cleanupPlanAndEngine(/*sync*/ false);
  if (state == ExecutionState::WAITING) {
    return state;
  }

  extras.openObject(/*unindexed*/ true);
  _warnings.toVelocyPack(extras);

  if (!_snippets.empty()) {
    executionStatsGuard().doUnderLock([&](auto& executionStats) {
      executionStats.requests += _numRequests.load(std::memory_order_relaxed);
      executionStats.setPeakMemoryUsage(_resourceMonitor->peak());
      executionStats.setExecutionTime(queryTime());
      executionStats.setIntermediateCommits(
          _trx->state()->numIntermediateCommits());
      for (auto& engine : _snippets) {
        engine->collectExecutionStats(executionStats);
      }

      // execution statistics
      extras.add(VPackValue("stats"));
      executionStats.toVelocyPack(extras, _queryOptions.fullCount);
    });

    bool keepPlan =
        !_planSliceCopy.isNone() &&
        _queryOptions.profile >= ProfileLevel::Blocks &&
        ServerState::isSingleServerOrCoordinator(_trx->state()->serverRole());

    if (keepPlan) {
      extras.add("plan", _planSliceCopy.slice());
      if (!planHash().empty()) {
        extras.add("planHash", VPackValue(planHash()));
      }
    }
  }

  double now = currentSteadyClockValue();
  if (_queryProfile != nullptr &&
      _queryOptions.profile >= ProfileLevel::Basic) {
    _queryProfile->setStateDone(QueryExecutionState::ValueType::FINALIZATION);
    _queryProfile->toVelocyPack(extras);
  }
  extras.close();

  setResult({TRI_ERROR_NO_ERROR});

  LOG_TOPIC("95996", DEBUG, Logger::QUERIES)
      << now - _startTime << " Query::finalize:returning"
      << " this: " << (uintptr_t)this;

  return ExecutionState::DONE;
}

/// @brief parse an AQL query
QueryResult Query::parse() {
  // only used in case case of failure
  QueryResult result;

  try {
    init(/*createProfile*/ false);
    Parser parser(*this, &_warnings, *_ast, _queryString);
    return parser.parseWithDetails();

  } catch (Exception const& ex) {
    result.reset(Result(ex.code(), ex.message()));
  } catch (std::bad_alloc const&) {
    result.reset(Result(TRI_ERROR_OUT_OF_MEMORY));
  } catch (std::exception const& ex) {
    result.reset(Result(TRI_ERROR_INTERNAL, ex.what()));
  }

  TRI_ASSERT(result.fail());
  return result;
}

/// @brief explain an AQL query
QueryResult Query::explain() {
  QueryResult result;
  result.extra = std::make_shared<VPackBuilder>();

  VPackOptions options;
  options.checkAttributeUniqueness = false;
  options.buildUnindexedArrays = true;
  result.data = std::make_shared<VPackBuilder>(&options);

  try {
    if (tryLoadPlanFromCache()) {
      TRI_ASSERT(_planCacheKey.has_value());
      TRI_ASSERT(!_planSliceCopy.isNone());

      enterState(QueryExecutionState::ValueType::FINALIZATION);
      result.data->add(_planSliceCopy);
      {
        VPackBuilder& b = *result.extra;
        VPackObjectBuilder guard(&b, /*unindexed*/ true);
        b.add("planHash",
              VPackValue(ExecutionPlan::fingerprintString(
                  ExecutionPlan::fingerprint(_planSliceCopy.slice()))));
        // warnings
        TRI_ASSERT(_warnings.empty());
        _warnings.toVelocyPack(b);
        b.add(VPackValue("stats"));
        {
          // optimizer statistics
          ensureEndTime();
          VPackObjectBuilder guard(&b, /*unindexed*/ true);
          Optimizer::Stats::toVelocyPackForCachedPlan(b);
          b.add("peakMemoryUsage", VPackValue(_resourceMonitor->peak()));
        }
        result.planCacheKey = _planCacheKey->hash();
      }
      return result;
    }

    init(/*createProfile*/ false);
    enterState(QueryExecutionState::ValueType::PARSING);

    Parser parser(*this, &_warnings, *_ast, _queryString);
    parser.parse();

    // any usage of one of the following features make the query ineligible
    // for query plan caching (at least for now):
    if (_queryOptions.optimizePlanForCaching &&
        (_ast->containsUpsertNode() ||
         _ast->containsAttributeNameValueBindParameters() ||
         _ast->containsCollectionNameValueBindParameters() ||
         _ast->containsGraphNameValueBindParameters() ||
         _ast->containsTraversalDepthValueBindParameters() ||
         _ast->containsUpsertLookupValueBindParameters() ||
         !_warnings.empty())) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_QUERY_NOT_ELIGIBLE_FOR_PLAN_CACHING);
    }

    // put in bind parameters
    parser.ast()->injectBindParametersFirstStage(_bindParameters,
                                                 this->resolver());
    _ast->injectBindParametersSecondStage(_bindParameters);
    _bindParameters.validateAllUsed();

    _ast->addGraphNodeImplicitVertexCollections(this->resolver());

    // optimize and validate the ast
    enterState(QueryExecutionState::ValueType::AST_OPTIMIZATION);

    // create the transaction object
    _trx = AqlTransaction::create(_transactionContext, _collections,
                                  _queryOptions.transactionOptions);

    enterState(QueryExecutionState::ValueType::LOADING_COLLECTIONS);

    Result res = _trx->begin();

    if (!res.ok()) {
      THROW_ARANGO_EXCEPTION(res);
    }

    _ast->validateAndOptimize(*_trx, {.optimizeNonCacheable = true});

    enterState(QueryExecutionState::ValueType::PLAN_INSTANTIATION);
    std::unique_ptr<ExecutionPlan> plan =
        ExecutionPlan::instantiateFromAst(parser.ast(), true);

    TRI_ASSERT(plan != nullptr);
    injectVertexCollectionIntoGraphNodes(*plan);

    // Run the query optimizer:
    enterState(QueryExecutionState::ValueType::PLAN_OPTIMIZATION);
    Optimizer opt(*_resourceMonitor, _queryOptions.maxNumberOfPlans);
    // get enabled/disabled rules
    opt.createPlans(std::move(plan), _queryOptions);

    enterState(QueryExecutionState::ValueType::FINALIZATION);

    auto preparePlanForSerialization =
        [&](std::unique_ptr<ExecutionPlan> const& plan) {
          plan->findVarUsage();
          plan->planRegisters(_queryOptions.explainRegisters);
          plan->findCollectionAccessVariables();
          plan->prepareTraversalOptions();
        };

    // build serialization flags for execution plan
    unsigned flags = ExecutionPlan::buildSerializationFlags(
        _queryOptions.verbosePlans, _queryOptions.explainInternals,
        _queryOptions.explainRegisters == ExplainRegisterPlan::Yes);

    ResourceUsageScope scope(*_resourceMonitor);

    if (_queryOptions.allPlans) {
      VPackArrayBuilder guard(result.data.get());

      size_t previousSize = result.data->bufferRef().byteSize();
      auto const& plans = opt.getPlans();
      for (auto& it : plans) {
        auto& pln = it.first;
        TRI_ASSERT(pln != nullptr);

        preparePlanForSerialization(pln);

        pln->toVelocyPack(
            *result.data, flags,
            buildSerializeQueryDataCallback({.includeNumericIds = false,
                                             .includeViews = true,
                                             .includeViewsSeparately = false}));
        TRI_IF_FAILURE("Query::serializePlans1") {
          THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
        }

        // memory accounting for different execution plans
        size_t currentSize = result.data->bufferRef().byteSize();
        scope.increase(currentSize - previousSize);
        previousSize = currentSize;

        TRI_IF_FAILURE("Query::serializePlans2") {
          THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
        }
      }
      // cachability not available here
      result.cached = false;
    } else {
      std::unique_ptr<ExecutionPlan> bestPlan =
          opt.stealBest();  // Now we own the best one again
      TRI_ASSERT(bestPlan != nullptr);

      preparePlanForSerialization(bestPlan);
      bestPlan->toVelocyPack(
          *result.data, flags,
          buildSerializeQueryDataCallback({.includeNumericIds = false,
                                           .includeViews = true,
                                           .includeViewsSeparately = false}));

      TRI_IF_FAILURE("Query::serializePlans1") {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
      }

      scope.increase(result.data->bufferRef().byteSize());

      TRI_IF_FAILURE("Query::serializePlans2") {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
      }

      // cachability
      result.cached = (!_queryString.empty() && !isModificationQuery() &&
                       _warnings.empty() && _ast->root()->isCacheable());

      if (_planCacheKey.has_value()) {
        // if query parsing/optimization produces warnings. we must disable
        // query plan caching. additionally, if the query contains a
        // REMOTE_SINGLE/REMOTE_MULTIPLE node, we must also disable caching,
        // because these node types do not have constructors for being
        // created from serialized velocypack input
        bool canCachePlan = _warnings.empty() &&
                            !bestPlan->contains(ExecutionNode::REMOTE_SINGLE) &&
                            !bestPlan->contains(ExecutionNode::REMOTE_MULTIPLE);

        if (canCachePlan) {
          // store result plan in query plan cache
          storePlanInCache(*bestPlan);
        } else {
          // do not store plan in cache
          _planCacheKey.reset();
        }
      }
    }

    // the query object no owns the memory used by the plan(s)
    _planMemoryUsage += scope.trackedAndSteal();

    // technically no need to commit, as we are only explaining here
    auto commitResult = _trx->commit();
    if (commitResult.fail()) {
      THROW_ARANGO_EXCEPTION(commitResult);
    }

    {
      VPackBuilder& b = *result.extra;
      VPackObjectBuilder guard(&b, /*unindexed*/ true);
      if (!_queryOptions.allPlans) {
        b.add("planHash",
              VPackValue(ExecutionPlan::fingerprintString(
                  ExecutionPlan::fingerprint(result.data->slice()))));
      }
      // warnings
      _warnings.toVelocyPack(b);
      b.add(VPackValue("stats"));
      {
        // optimizer statistics
        ensureEndTime();
        VPackObjectBuilder guard(&b, /*unindexed*/ true);
        opt.toVelocyPack(b);
        b.add("peakMemoryUsage", VPackValue(_resourceMonitor->peak()));
        // Even though there is a execution time this remains to be called
        // executionTime for backwards compatibility reasons
        b.add("executionTime", VPackValue(queryTime()));
      }
    }
  } catch (Exception const& ex) {
    result.reset(Result(
        ex.code(),
        absl::StrCat(ex.message(),
                     QueryExecutionState::toStringWithPrefix(_execState))));
  } catch (std::bad_alloc const&) {
    result.reset(Result(
        TRI_ERROR_OUT_OF_MEMORY,
        absl::StrCat(TRI_errno_string(TRI_ERROR_OUT_OF_MEMORY),
                     QueryExecutionState::toStringWithPrefix(_execState))));
  } catch (std::exception const& ex) {
    result.reset(Result(
        TRI_ERROR_INTERNAL,
        absl::StrCat(ex.what(),
                     QueryExecutionState::toStringWithPrefix(_execState))));
  }

  // will be returned in success or failure case
  return result;
}

bool Query::isModificationQuery() const noexcept {
  TRI_ASSERT(_ast != nullptr);
  return _ast->containsModificationNode();
}

bool Query::isAsyncQuery() const noexcept {
  TRI_ASSERT(_ast != nullptr);
  return _ast->canApplyParallelism();
}

/// @brief build traverser engines. only used on DB servers
void buildTraverserEngines(velocypack::Slice /*traverserSlice*/,
                           velocypack::Builder& /*answerBuilder*/) {}

/// @brief initializes the query
void Query::init(bool createProfile) {
  TRI_ASSERT(!_queryProfile && !_ast);
  if (_queryProfile || _ast) {
    // already called
    return;
  }

  TRI_ASSERT(_queryProfile == nullptr);
  // adds query to QueryList which is needed for /_api/query/current
  if (createProfile && !ServerState::instance()->isDBServer()) {
    _queryProfile = std::make_unique<QueryProfile>(*this);
  }
  enterState(QueryExecutionState::ValueType::INITIALIZATION);

  TRI_ASSERT(_ast == nullptr);
  AstPropertiesFlagsType flags = AstPropertyFlag::AST_FLAG_DEFAULT;
  // Create a plan that can be executed with different sets of bind
  // parameters.
  if (_queryOptions.optimizePlanForCaching) {
    flags |= AstPropertyFlag::NON_CONST_PARAMETERS;
  }
  _ast = std::make_unique<Ast>(*this, flags);
}

void Query::registerQueryInTransactionState() {
  TRI_ASSERT(!_registeredQueryInTrx);
  // register ourselves in the TransactionState
  _trx->state()->beginQuery(resourceMonitorAsSharedPtr(),
                            isModificationQuery());
  _registeredQueryInTrx = true;
}

void Query::unregisterQueryInTransactionState() noexcept {
  if (_registeredQueryInTrx) {
    TRI_ASSERT(_trx != nullptr && _trx->state() != nullptr);
    // unregister ourselves in the TransactionState
    _trx->state()->endQuery(isModificationQuery());
    _registeredQueryInTrx = false;
  }
}

/// @brief calculate a hash for the query, once
uint64_t Query::hash() {
  if (!_queryHashCalculated) {
    _queryHash = calculateHash();
    _queryHashCalculated = true;
  }
  return _queryHash;
}

/// @brief whether or not the query plan cache can be used for the query
bool Query::canUsePlanCache() const noexcept {
  if (!_queryOptions.optimizePlanForCaching) {
    return false;
  }
  if (_queryOptions.allPlans) {
    // if we are required to return all plans, we cannot simply retrieve
    // a single plan from the plan cache.
    return false;
  }
  if (_queryOptions.explainRegisters == ExplainRegisterPlan::Yes) {
    // if we are required to return register information, we cannot use a
    // cached plan.
    return false;
  }
  if (!_queryOptions.optimizerRules.empty()) {
    // user-defined setting of optimizer rules. we don't want to
    // distinguish between multiple plans for the same query but with
    // different sets of optimizer rules, so we simply bail out here.
    return false;
  }
#ifdef USE_ENTERPRISE
  // declaring any inaccessible collections in the query options
  // disables plan caching, because otherwise the inaccessible
  // collections would need to become part of the cached plan.
  if (!_queryOptions.inaccessibleCollections.empty()) {
    return false;
  }
#endif
  // restricting the query to certain shards via options disables
  // plan caching.
  if (!_queryOptions.restrictToShards.empty()) {
    return false;
  }

  return true;
}

/// @brief log a query
void Query::logAtStart() const {
  if (_queryString.empty() ||
      !vocbase().server().hasFeature<QueryRegistryFeature>()) {
    return;
  }
  auto const& feature = vocbase().server().getFeature<QueryRegistryFeature>();
  size_t maxLength = feature.maxQueryStringLength();

  LOG_TOPIC("8a86a", TRACE, Logger::QUERIES)
      << "executing query " << _queryId << ": '"
      << _queryString.extract(maxLength) << "'";
}

void Query::logDataAccessAtStart() const {
  if (!logsDataAccess(_queryString, _queryOptions)) {
    return;
  }
  auto const writes = accessedCollectionNames(collections(), true);
  LOG_SECURITY("e2a74", DEBUG, Logger::QUERIES, LogSecurity::DataAccess)
      << "dml: " << (writes.empty() ? "read-only" : "modifying")
      << " AQL query started, query " << _queryId
      << streamingTransactionField(*_transactionContext) << ", database '"
      << _vocbase.name() << "', reading ["
      << accessedCollectionNames(collections(), false) << "], writing ["
      << writes << "]";
}

void Query::logAtEnd() const {
  if (_queryString.empty() ||
      !vocbase().server().hasFeature<QueryRegistryFeature>()) {
    return;
  }

  auto const& feature = vocbase().server().getFeature<QueryRegistryFeature>();

  // log failed queries?
  bool logFailed = feature.logFailedQueries() && result().fail();
  // log queries exceeding memory usage threshold
  bool logMemoryUsage =
      resourceMonitor().peak() >= feature.peakMemoryUsageThreshold();

  if (!logFailed && !logMemoryUsage) {
    return;
  }

  size_t maxLength = feature.maxQueryStringLength();

  std::string bindParameters;
  if (feature.trackBindVars()) {
    // also log bind variables
    stringifyBindParameters(bindParameters, ", bind vars: ", maxLength);
  }

  std::string dataSources;
  if (feature.trackDataSources()) {
    stringifyDataSources(dataSources, ", data sources: ");
  }

  if (logFailed) {
    LOG_TOPIC("d499d", WARN, Logger::QUERIES)
        << "AQL " << (queryOptions().stream ? "streaming " : "") << "query '"
        << extractQueryString(maxLength, feature.trackQueryString()) << "'"
        << bindParameters << dataSources << ", database: " << vocbase().name()
        << ", user: " << user() << ", id: " << _queryId << ", token: QRY"
        << _queryId << ", peak memory usage: " << resourceMonitor().peak()
        << " failed with exit code " << result().errorNumber() << ": "
        << result().errorMessage() << ", took: " << Logger::FIXED(queryTime());
  } else {
    LOG_TOPIC("e0b7c", WARN, Logger::QUERIES)
        << "AQL " << (queryOptions().stream ? "streaming " : "") << "query '"
        << extractQueryString(maxLength, feature.trackQueryString()) << "'"
        << bindParameters << dataSources << ", database: " << vocbase().name()
        << ", user: " << user() << ", id: " << _queryId << ", token: QRY"
        << _queryId << ", peak memory usage: " << resourceMonitor().peak()
        << " used more memory than configured memory usage alerting "
           "threshold "
        << feature.peakMemoryUsageThreshold()
        << ", took: " << Logger::FIXED(queryTime());
  }
}

void Query::trackExecutionStart() noexcept {
  // We should do this only once
  double expectedTime{0};
  if (_startExecutionTime.compare_exchange_strong(expectedTime,
                                                  currentSteadyClockValue())) {
    auto& queryRegistryFeature =
        vocbase().server().getFeature<QueryRegistryFeature>();
    queryRegistryFeature.trackQueryStart();
    _isExecuting = true;
  }
}

void Query::trackExecutionEnd() noexcept {
  bool expected = true;
  if (_isExecuting.compare_exchange_strong(expected, false)) {
    _endExecutionTime = currentSteadyClockValue();
    auto& queryRegistryFeature =
        vocbase().server().getFeature<QueryRegistryFeature>();
    queryRegistryFeature.trackQueryEnd(executionTime());
  }
}

std::string Query::extractQueryString(size_t maxLength, bool show) const {
  if (!show) {
    return "<hidden>";
  }
  return queryString().extract(maxLength);
}

void Query::stringifyBindParameters(std::string& out, std::string_view prefix,
                                    size_t maxLength) const {
  auto bp = bindParametersAsBuilder();
  if (bp != nullptr && !bp->slice().isNone() && maxLength >= 3) {
    // append prefix, e.g. "bind parameters: "
    out.append(prefix);
    size_t const initialLength = out.size();

    // dump at most maxLength chars of bind parameters into our output
    // string
    velocypack::SizeConstrainedStringSink sink(&out, maxLength + initialLength);
    velocypack::Dumper dumper(&sink);
    dumper.dump(bp->slice());

    if (sink.overflowed()) {
      // truncate value with "..."
      TRI_ASSERT(initialLength + maxLength >= 3);
      out.resize(initialLength + maxLength - 3);
      absl::StrAppend(&out, "... (",
                      sink.unconstrainedLength() - initialLength - maxLength,
                      ")");
    }
  }
}

void Query::stringifyDataSources(std::string& out,
                                 std::string_view prefix) const {
  auto const d = collectionNames();
  if (!d.empty()) {
    out.append(prefix);
    out.push_back('[');

    velocypack::StringSink sink(&out);
    velocypack::Dumper dumper(&sink);
    size_t i = 0;
    for (auto const& dn : d) {
      if (i > 0) {
        out.push_back(',');
      }
      dumper.appendString(dn.data(), dn.size());
      ++i;
    }
    out.push_back(']');
  }
}

/// @brief calculate a hash value for the query and bind parameters
uint64_t Query::calculateHash() const {
  if (_queryString.empty()) {
    return kDontCache;
  }

  // hash the query string first
  uint64_t hashval = _queryString.hash();

  // handle "fullCount" option. if this option is set, the query result will
  // be different to when it is not set!
  if (_queryOptions.fullCount) {
    hashval =
        fasthash64(::fullcountTrue.data(), ::fullcountTrue.size(), hashval);
  } else {
    hashval =
        fasthash64(::fullcountFalse.data(), ::fullcountFalse.size(), hashval);
  }

  // handle "count" option
  if (_queryOptions.count) {
    hashval = fasthash64(::countTrue.data(), ::countTrue.size(), hashval);
  } else {
    hashval = fasthash64(::countFalse.data(), ::countFalse.size(), hashval);
  }

  // also hash "optimizer.rules" options
  for (auto const& rule : _queryOptions.optimizerRules) {
    hashval = VELOCYPACK_HASH(rule.data(), rule.size(), hashval);
  }
  // blend query hash with bind parameters
  return hashval ^ _bindParameters.hash();
}

/// @brief whether or not the query results cache can be used for the query
bool Query::canUseResultsCache() const {
  bool isCachingAllowed = !_transactionContext->isStreaming() ||
                          _transactionContext->isReadOnlyTransaction();

  if (!isCachingAllowed || _queryString.size() < 8 || _queryOptions.silent) {
    return false;
  }

  auto queryCacheMode = QueryCache::instance()->mode();

  if (_queryOptions.cache && (queryCacheMode == CACHE_ALWAYS_ON ||
                              queryCacheMode == CACHE_ON_DEMAND)) {
    // cache mode is set to always on or on-demand...
    // query will only be cached if `cache` attribute is not set to false

    // cannot use query cache on a coordinator at the moment
    return !ServerState::instance()->isRunningInCluster();
  }

  return false;
}

Result Query::result() const {
  std::lock_guard<std::mutex> guard{_resultMutex};
  return _result.value_or(Result{});
}

void Query::setResult(Result&& res) noexcept {
  std::lock_guard<std::mutex> guard{_resultMutex};
  if (!_result.has_value()) {
    _result = std::move(res);
  }
}

/// @brief enter a new state
void Query::enterState(QueryExecutionState::ValueType state) {
  LOG_TOPIC("d8767", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime)
      << " Query::enterState: " << QueryExecutionState::toString(state)
      << " this: " << (uintptr_t)this;
  if (_queryProfile != nullptr) {
    // record timing for previous state
    _queryProfile->setStateDone(_execState);
  }

  // and adjust the state
  _execState = state;
}

/// @brief cleanup plan and engine for current query
ExecutionState Query::cleanupPlanAndEngine(bool sync) {
  // Before transaction is destroyed we should wait for all async tasks to
  // finish so they don't use trx object. We do this only if this is a sync
  // operation otherwise we do not want to stall the caller
  if (sync) {
    for (auto const& snippet : _snippets) {
      snippet->stopAsyncTasks();
    }
  }
  trackExecutionEnd();

  {
    std::unique_lock<std::mutex> guard{_resultMutex};
    if (!_postProcessingDone) {
      _postProcessingDone = true;

      guard.unlock();

      try {
        handlePostProcessing();
      } catch (std::exception const& ex) {
        LOG_TOPIC("48fde", WARN, Logger::QUERIES)
            << "caught exception during query postprocessing: " << ex.what();
      }
    }
  }

  if (sync && _sharedState) {
    _sharedState->resetWakeupHandler();
    auto state = cleanupTrxAndEngines();
    while (state == ExecutionState::WAITING) {
      _sharedState->waitForAsyncWakeup();
      state = cleanupTrxAndEngines();
    }
    return state;
  }

  return cleanupTrxAndEngines();
}

void Query::unregisterSnippets() {
  if (!_snippets.empty() && ServerState::instance()->isCoordinator()) {
    auto* registry = QueryRegistryFeature::registry();
    if (registry) {
      registry->unregisterSnippets(_snippets);
    }
  }
}

void Query::handlePostProcessing(QueryList& querylist) {
  Query::QuerySerializationOptions const options{
      .includeUser = true,
      .includeQueryString = querylist.trackQueryString(),
      .includeBindParameters = querylist.trackBindVars(),
      .includeDataSources = querylist.trackDataSources(),
      // always true because the query is already finalized
      .includeResultCode = true,
      .queryStringMaxLength = querylist.maxQueryStringLength(),
  };

  // count rows only when all blocks finished
  bool const blocksDone =
      result().ok() && !_queryKilled.load(std::memory_order_acquire);
  bool planReported = false;
  auto reportPlanOnce = [&]() {
    if (!planReported) {
      planReported = true;
      try {
        reportPlan(blocksDone, options);
      } catch (...) {
        _finishedPlan.clear();
      }
    }
  };

  // building the query slice is expensive. only do it if we actually need
  // to log the query.
  std::shared_ptr<velocypack::String> querySlice;
  auto buildQuerySlice = [&querySlice, &options, &reportPlanOnce, this]() {
    if (querySlice == nullptr) {
      reportPlanOnce();
      velocypack::Builder builder;
      toVelocyPack(builder, /*isCurrent*/ false, options);

      querySlice = std::make_shared<velocypack::String>(builder.slice());
    }
    return querySlice;
  };

  // check if the query is considered a slow query and needs special
  // treatment
  double threshold = queryOptions().stream
                         ? querylist.slowStreamingQueryThreshold()
                         : querylist.slowQueryThreshold();

  bool isSlowQuery = (querylist.trackSlowQueries() &&
                      queryTime() >= threshold && threshold >= 0.0);

  // count only, build the plan when an entry is stored
  std::string misestimated;
  if (queryOptions().misestimateFactor > 0.0 && blocksDone &&
      (isSlowQuery || querylist.logMisestimates())) {
    try {
      reportMisestimated(misestimated, options);
    } catch (...) {
      misestimated.clear();
    }
  }

  if (isSlowQuery) {
    // yes.
    try {
      TRI_IF_FAILURE("QueryList::remove") {
        THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
      }

      auto& queryRegistryFeature =
          vocbase().server().getFeature<QueryRegistryFeature>();
      queryRegistryFeature.trackSlowQuery(queryTime());
      logSlow(options, misestimated);

      querylist.trackSlow(buildQuerySlice());
    } catch (...) {
    }
  }

  if (!misestimated.empty() && querylist.logMisestimates()) {
    try {
      logMisestimated(options, misestimated);
    } catch (...) {
    }
  }

  if (vocbase().server().hasFeature<QueryInfoLoggerFeature>()) {
    auto& qilf = vocbase().server().getFeature<QueryInfoLoggerFeature>();

    // building the query slice is expensive. only do it if we actually need
    // to log the query.
    if (qilf.shouldLog(vocbase().isSystem(), isSlowQuery)) {
      qilf.log(buildQuerySlice());
    }
  }
}

void Query::handlePostProcessing() {
  // For queries which do not enter execution phase at all
  // we need to ensure the existance of endTime because it is needed
  // later on
  ensureEndTime();
  // elapsed time since query start
  if (!queryOptions().skipAudit &&
      ServerState::instance()->isSingleServerOrCoordinator()) {
    try {
      auto queryList = vocbase().queryList();
      // internal queries that are excluded from audit logging will not be
      // logged here as slow queries, and will not be inserted into the
      // _queries system collection
      if (queryList != nullptr) {
        handlePostProcessing(*queryList);
      }

      // log to normal log
      logAtEnd();

      // log to audit log
      events::AqlQuery(*this);
    } catch (...) {
      // we must not make any exception escape from here!
    }
  }
}

/// @brief pass-thru a resolver object from the transaction context
CollectionNameResolver const& Query::resolver() const {
  return _transactionContext->resolver();
}

/// @brief create a transaction::Context
std::shared_ptr<transaction::Context> Query::newTrxContext() const {
  TRI_ASSERT(_transactionContext != nullptr);
  TRI_ASSERT(_trx != nullptr);

  if (_ast->canApplyParallelism() || _ast->containsAsyncPrefetch()) {
    // some degree of parallel execution. nodes should better not
    // share the transaction context, but create their own, non-shared
    // objects.
    TRI_ASSERT(!_ast->containsModificationNode());
    return _transactionContext->clone();
  }
  // no parallelism in this query. all parts can use the same
  // transaction context
  return _transactionContext;
}

velocypack::Options const& Query::vpackOptions() const {
  return *_transactionContext->getVPackOptions();
}

transaction::Methods& Query::trxForOptimization() {
  TRI_ASSERT(_execState != QueryExecutionState::ValueType::EXECUTION);
  TRI_ASSERT(_trx != nullptr);
  return *_trx;
}

void Query::addIntermediateCommits(uint64_t value) {
  TRI_ASSERT(_trx != nullptr);
  _trx->state()->addIntermediateCommits(value);
}

#ifdef ARANGODB_USE_GOOGLE_TESTS
void Query::initForTests() {
  this->init(/*createProfile*/ false);
  initTrxForTests();
}

void Query::initTrxForTests() {
  _trx = AqlTransaction::create(_transactionContext, _collections,
                                _queryOptions.transactionOptions,
                                std::unordered_set<std::string>{});
  // create the transaction object, but do not start it yet
  _trx->addHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL);  // only used on
                                                               // toplevel
  auto res = _trx->begin();
  TRI_ASSERT(res.ok());
}
#endif

/// @brief return the query's shared state
std::shared_ptr<SharedQueryState> Query::sharedState() const {
  return _sharedState;
}

ExecutionEngine* Query::rootEngine() const {
  if (!_snippets.empty()) {
    TRI_ASSERT(ServerState::instance()->isDBServer() ||
               _snippets[0]->engineId() == 0);
    return _snippets[0].get();
  }
  return nullptr;
}

namespace {
futures::Future<Result> finishDBServerParts(Query& query, ErrorCode errorCode) {
  TRI_ASSERT(ServerState::instance()->isCoordinator());
  auto const& serverQueryIds = query.serverQueryIds();
  TRI_ASSERT(!serverQueryIds.empty());

  auto& server = query.vocbase().server();

  NetworkFeature const& nf = server.getFeature<NetworkFeature>();
  network::ConnectionPool* pool = nf.pool();
  if (pool == nullptr) {
    return futures::makeFuture(Result{TRI_ERROR_SHUTTING_DOWN});
  }

  // used by hotbackup to prevent commits
  std::optional<transaction::Manager::TransactionCommitGuard> commitGuard;
  // If the query is not read-only, we want to acquire the transaction
  // commit lock as read lock, read-only queries can just proceed.
  // note that we only need to acquire the commit lock if the transaction
  // is actually about to commit (i.e. no error happened) and not about
  // to abort:
  if (query.isModificationQuery() && errorCode == TRI_ERROR_NO_ERROR) {
    auto* manager = server.getFeature<transaction::ManagerFeature>().manager();
    commitGuard.emplace(manager->getTransactionCommitGuard());
  }

  network::RequestOptions options;
  options.database = query.vocbase().name();
  options.timeout = network::Timeout(120.0);  // Picked arbitrarily
  switch (query.queryApiSynchronicity()) {
    case QueryContext::QueryApiSynchronicity::Asynchronous:
      options.continuationLane = RequestLane::CLUSTER_INTERNAL;
      break;
    case QueryContext::QueryApiSynchronicity::Synchronous:
      options.skipScheduler = true;
      break;
  }

  VPackBuffer<uint8_t> body;
  VPackBuilder builder(body);
  builder.openObject(true);
  builder.add(StaticStrings::Code, VPackValue(errorCode));
  builder.close();

  query.incHttpRequests(static_cast<unsigned>(serverQueryIds.size()));

  auto futureResponses = std::vector<futures::Future<network::Response>>{};
  futureResponses.reserve(serverQueryIds.size());
  for (auto const& [server, queryId, rebootId] : serverQueryIds) {
    TRI_ASSERT(!server.starts_with("server:"));

    auto f = network::sendRequestRetry(
        pool, "server:" + server, fuerte::RestVerb::Delete,
        absl::StrCat("/_api/aql/finish/", queryId), body, options);

    futureResponses.emplace_back(std::move(f));
  }

  std::vector<futures::Future<Result>> futures;
  futures.reserve(serverQueryIds.size());
  for (auto&& future : futureResponses) {
    if (query.queryApiSynchronicity() ==
        QueryContext::QueryApiSynchronicity::Synchronous) {
      // The caller is waiting synchronously. Because of that,
      // skipScheduler is set for the network requests sent here. Which
      // means the network thread will resolve the promise(s) without
      // going through the scheduler. We must avoid executing arbitrary
      // code on the network thread, and therefore have to wait here
      // before calling `.thenValue` or `co_await`ing the response-future.
      // The caller will be waiting synchronously anyway.
      future.wait();
    }

    auto ss = query.sharedState();
    TRI_ASSERT(ss != nullptr);

    auto f =
        std::move(future)
            .thenValue([ss, &query](network::Response&& res) mutable -> Result {
              // simon: checked until 3.5, shutdown result is always
              // ignored
              if (res.fail()) {
                return Result{network::fuerteToArangoErrorCode(res)};
              } else if (!res.slice().isObject()) {
                return Result(TRI_ERROR_CLUSTER_AQL_COMMUNICATION,
                              "shutdown response of DBServer is malformed");
              }

              if (VPackSlice val = res.slice().get("stats"); val.isObject()) {
                ss->executeLocked([&] {
                  query.executionStatsGuard().doUnderLock(
                      [&](auto& executionStats) {
                        executionStats.add(ExecutionStats(val));
                        if (auto s = val.get("intermediateCommits");
                            s.isNumber<uint64_t>()) {
                          query.addIntermediateCommits(s.getNumber<uint64_t>());
                        }
                      });
                });
              }
              // read "warnings" attribute if present and add it to
              // our query
              if (VPackSlice val = res.slice().get("warnings"); val.isArray()) {
                for (VPackSlice it : VPackArrayIterator(val)) {
                  if (it.isObject()) {
                    VPackSlice code = it.get("code");
                    VPackSlice message = it.get("message");
                    if (code.isNumber() && message.isString()) {
                      query.warnings().registerWarning(
                          ErrorCode{code.getNumericValue<int>()},
                          message.copyString());
                    }
                  }
                }
              }

              if (VPackSlice val = res.slice().get("code"); val.isNumber()) {
                return Result{ErrorCode{val.getNumericValue<int>()}};
              }
              return Result();
            })
            .thenError<std::exception>([](std::exception ptr) {
              return Result(TRI_ERROR_INTERNAL,
                            "unhandled query shutdown exception");
            });

    futures.emplace_back(std::move(f));
  }

  return futures::collectAll(std::move(futures))
      .thenValue([commitGuard = std::move(commitGuard)](
                     std::vector<futures::Try<Result>>&& results) -> Result {
        for (futures::Try<Result>& tryRes : results) {
          if (tryRes.get().fail()) {
            return std::move(tryRes).get();
          }
        }
        return Result();
      });
}
}  // namespace

ExecutionState Query::cleanupTrxAndEngines() {
  ShutdownState exp = _shutdownState.load(std::memory_order_relaxed);
  if (exp == ShutdownState::Done) {
    return ExecutionState::DONE;
  } else if (exp == ShutdownState::InProgress) {
    return ExecutionState::WAITING;
  }

  TRI_ASSERT(exp == ShutdownState::None);
  if (!_shutdownState.compare_exchange_strong(exp, ShutdownState::InProgress,
                                              std::memory_order_relaxed)) {
    return ExecutionState::WAITING;  // someone else got here
  }

  ScopeGuard endQueryGuard(
      [this]() noexcept { unregisterQueryInTransactionState(); });

  enterState(QueryExecutionState::ValueType::FINALIZATION);

  TRI_IF_FAILURE("Query::directKillBeforeQueryWillBeFinalized") {
    debugKillQuery();
  }

  // simon: do not unregister _queryProfile here, since kill() will be
  // called
  //        under the same QueryList lock

  // The above condition is not true if we have already waited.
  LOG_TOPIC("fc22c", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime) << " Query::finalize: before _trx->commit"
      << " this: " << (uintptr_t)this;

  // Only one thread is allowed to call commit
  if (result().ok()) {
    ScopeGuard guard([this]() noexcept {
      // If we exit here we need to throw the error.
      // The caller will handle the error and will call this method
      // again using an errorCode != NO_ERROR.
      // If we do not reset to None here, this additional call will cause
      // endless looping.
      _shutdownState.store(ShutdownState::None, std::memory_order_relaxed);
    });
    futures::Future<Result> commitResult = _trx->commitAsync();
    if (commitResult.waitAndGet().fail()) {
      THROW_ARANGO_EXCEPTION(std::move(commitResult).waitAndGet());
    }
    TRI_IF_FAILURE("Query::finalize_before_done") {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_DEBUG);
    }
    // We succeeded with commit. Let us cancel the guard
    // The state of "in progress" is now correct if we exit the method.
    guard.cancel();
  }

  TRI_IF_FAILURE("Query::directKillAfterQueryWillBeFinalized") {
    debugKillQuery();
  }

  LOG_TOPIC("7ef18", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime)
      << " Query::finalize: before cleanupPlanAndEngine"
      << " this: " << (uintptr_t)this;

  if (_serverQueryIds.empty()) {
    _shutdownState.store(ShutdownState::Done, std::memory_order_relaxed);
    return ExecutionState::DONE;
  }

  TRI_ASSERT(ServerState::instance()->isCoordinator());
  TRI_ASSERT(_sharedState);
  try {
    TRI_IF_FAILURE("Query::finalize_error_on_finish_db_servers") {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_INTERNAL_AQL);
    }
    ::finishDBServerParts(*this, result().errorNumber())
        .thenFinal([ss = _sharedState, this](futures::Try<Result>&& tryResult) {
          auto&& r =
              basics::catchToResult([&] { return std::move(tryResult).get(); });
          LOG_TOPIC_IF("fd31e", INFO, Logger::QUERIES,
                       r.fail() && r.isNot(TRI_ERROR_HTTP_NOT_FOUND))
              << "received error from DBServer on query finalization: "
              << r.errorNumber() << ", '" << r.errorMessage() << "'";
          _sharedState->executeAndWakeup([&] {
            _shutdownState.store(ShutdownState::Done,
                                 std::memory_order_relaxed);
            TRI_IF_FAILURE("Query::killDuringSuspendedPrepare") {
              _shutdownState.notify_one();
            }
            return true;
          });
        });

    TRI_IF_FAILURE("Query::directKillAfterDBServerFinishRequests") {
      debugKillQuery();
    }

    return ExecutionState::WAITING;
  } catch (...) {
    // In case of any error that happened in sending out the requests
    // we simply reset to done, we tried to cleanup the engines.
    // we only get here if something in the network stack is out of order.
    // so there is no need to retry on cleaning up the engines, caller can
    // continue Also note: If an error in cleanup happens the query was
    // completed already, so this error does not need to be reported to
    // client.
    _shutdownState.store(ShutdownState::Done, std::memory_order_relaxed);

    if (isModificationQuery()) {
      // For modification queries these left-over locks will have negative
      // side effects We will report those to the user. Lingering Read-locks
      // should not block the system.
      std::vector<std::string_view> writeLocked{};
      std::vector<std::string_view> exclusiveLocked{};
      _collections.visit([&](std::string const& name, Collection& col) -> bool {
        switch (col.accessType()) {
          case AccessMode::Type::WRITE: {
            writeLocked.emplace_back(name);
            break;
          }
          case AccessMode::Type::EXCLUSIVE: {
            exclusiveLocked.emplace_back(name);
            break;
          }
          default:
            // We do not need to capture reads.
            break;
        }
        return true;
      });
      LOG_TOPIC("63572", WARN, Logger::QUERIES)
          << " Failed to cleanup leftovers of a query due to communication "
             "errors. "
          << " The DBServers will eventually clean up the state. The "
             "following locks still exist: write: "
          << writeLocked
          << ": you may not drop these collections until the locks time "
             "out."
          << " exclusive: " << exclusiveLocked
          << ": you may not be able to write into these collections until "
             "the locks time out.";

      for (auto const& [server, queryId, rebootId] : _serverQueryIds) {
        // note: if the text structure of this message is changed, it is
        // likely that some test in
        // tests/js/client/shell/aql-failures-cluster.js also needs to be
        // adjusted to honor the new message structure.
        auto msg = absl::StrCat(
            "Failed to send unlock request DELETE /_api/aql/finish/", queryId,
            " to server:", server, " in database ", vocbase().name());
        LOG_TOPIC("7c10f", WARN, Logger::QUERIES) << msg;
        _warnings.registerWarning(TRI_ERROR_CLUSTER_AQL_COMMUNICATION,
                                  std::move(msg));
      }
    }
    return ExecutionState::DONE;
  }
}

void Query::injectVertexCollectionIntoGraphNodes(ExecutionPlan& plan) {
  containers::SmallVector<ExecutionNode*, 8> graphNodes;

  plan.findNodesOfType(graphNodes,
                       {ExecutionNode::TRAVERSAL, ExecutionNode::SHORTEST_PATH,
                        ExecutionNode::ENUMERATE_PATHS},
                       true);
  for (auto& node : graphNodes) {
    auto graphNode = ExecutionNode::castTo<GraphNode*>(node);
    auto const& vCols = graphNode->vertexColls();

    if (vCols.empty()) {
      auto& myResolver = resolver();

      // In case our graphNode does not have any collections added yet,
      // we need to visit all query-known collections and add the
      // vertex collections.
      collections().visit([&myResolver, graphNode](std::string const& name,
                                                   Collection& collection) {
        // If resolver cannot resolve this collection
        // it has to be a view.
        if (myResolver.getCollection(name)) {
          // All known edge collections will be ignored by this call!
          graphNode->injectVertexCollection(collection);
        }
        return true;
      });
    }
  }
}

void Query::debugKillQuery() {
#ifndef ARANGODB_ENABLE_FAILURE_TESTS
  TRI_ASSERT(false);
#else
  if (_wasDebugKilled) {
    return;
  }
  bool usingSystemCollection = false;
  // Ignore queries on System collections, we do not want them to hit
  // failure points note that we must call the _const_ version of
  // collections() here, because the non-const version will trigger an
  // assertion failure if the query is already executing!
  const_cast<Query const*>(this)->collections().visit(
      [&usingSystemCollection](std::string const&,
                               Collection const& col) -> bool {
        if (col.getCollection()->system()) {
          usingSystemCollection = true;
          return false;
        }
        return true;
      });

  if (usingSystemCollection) {
    return;
  }

  _wasDebugKilled = true;
  // A query can only be killed under certain circumstances.
  // We assert here that one of those is true.
  // a) Query is in the list of current queries, this can be requested by
  // the user and the query can be killed by user b) Query is in the query
  // registry. In this case the query registry can hit a timeout, which
  // triggers the kill c) The query id has been handed out to the user
  // (stream query only)
  bool isStreaming = queryOptions().stream;
  bool isInList = false;
  bool isInRegistry = false;
  auto const& queryList = vocbase().queryList();
  if (queryList->enabled()) {
    auto const& current = queryList->listCurrent();
    for (auto const& it : current) {
      auto slice = it->slice();
      TRI_ASSERT(slice.isObject());
      TRI_ASSERT(slice.hasKey("id"));
      if (auto id = slice.get("id");
          id.isString() && id.stringView() == std::to_string(_queryId)) {
        isInList = true;
        break;
      }
    }
  }

  QueryRegistry* registry = QueryRegistryFeature::registry();
  if (registry != nullptr) {
    isInRegistry = registry->queryIsRegistered(_queryId);
  }
  TRI_ASSERT(isInList || isStreaming || isInRegistry ||
             _execState == QueryExecutionState::ValueType::FINALIZATION)
      << "_execState " << (int)_execState.load() << " queryList->enabled() "
      << queryList->enabled();
  kill();
#endif
}

/// @brief prepare a query out of some velocypack data.
/// only to be used on single server or coordinator.
/// never call this on a DB server!
void Query::prepareFromVelocyPackWithoutInstantiate(
    velocypack::Slice querySlice, velocypack::Slice collections,
    velocypack::Slice views, velocypack::Slice variables) {
  // Note that the `views` slice can either be None or a list of views.
  // Both usages are allowed and are used in the code!
  TRI_ASSERT(!ServerState::instance()->isDBServer());

  LOG_TOPIC("9636f", DEBUG, Logger::QUERIES)
      << elapsedSince(_startTime)
      << " Query::prepareFromVelocyPackWithoutInstantiate"
      << " this: " << (uintptr_t)this;

  // track memory usage
  ResourceUsageScope scope(*_resourceMonitor);
  scope.increase(querySlice.byteSize() + collections.byteSize() +
                 variables.byteSize());

  _planMemoryUsage += scope.trackedAndSteal();

  init(/*createProfile*/ true);

  if (auto val = querySlice.get("isModificationQuery"); val.isTrue()) {
    _ast->setContainsModificationNode();
  }
  if (auto val = querySlice.get("isAsyncQuery"); val.isTrue()) {
    _ast->setContainsParallelNode();
  }

  enterState(QueryExecutionState::ValueType::LOADING_COLLECTIONS);

  ExecutionPlan::getCollectionsFromVelocyPack(_collections, collections);
  if (views.isArray()) {
    ExecutionPlan::extendCollectionsByViewsFromVelocyPack(_collections, views);
  }

  _ast->variables()->fromVelocyPack(variables);
  // creating the plan may have produced some collections
  // we need to add them to the transaction now (otherwise the query will
  // fail)

  TRI_ASSERT(_trx == nullptr);
  // needs to be created after the AST collected all collections
  std::unordered_set<std::string> inaccessibleCollections;
#ifdef USE_ENTERPRISE
  if (_queryOptions.transactionOptions.skipInaccessibleCollections) {
    inaccessibleCollections = _queryOptions.inaccessibleCollections;
  }
#endif

  _trx = AqlTransaction::create(_transactionContext, _collections,
                                _queryOptions.transactionOptions,
                                std::move(inaccessibleCollections));

  // create the transaction object, but do not start the transaction yet
  _trx->addHint(transaction::Hints::Hint::FROM_TOPLEVEL_AQL);  // only used on
                                                               // toplevel

  _allowDirtyReads = _trx->state()->options().allowDirtyReads;

  Result res = _trx->begin();
  if (!res.ok()) {
    THROW_ARANGO_EXCEPTION(res);
  }

  TRI_IF_FAILURE("Query::setupLockTimeout") {
    if (!_trx->state()->isReadOnlyTransaction() &&
        RandomGenerator::interval(uint32_t(100)) >= 95) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_LOCK_TIMEOUT);
    }
  }

  enterState(QueryExecutionState::ValueType::PARSING);
}

async<void> Query::instantiatePlan(velocypack::Slice querySlice) {
  bool const planRegisters = !_queryString.empty();

  auto plan = ExecutionPlan::instantiateFromVelocyPack(_ast.get(), querySlice);
  TRI_ASSERT(plan != nullptr);

  co_await ExecutionEngine::instantiateFromPlan(*this, *plan, planRegisters);
  _plans.push_back(std::move(plan));
  TRI_ASSERT(!_snippets.empty());
  TRI_ASSERT(!_trx->state()->isDBServer() || _snippets.back()->engineId() != 0);

  TRI_ASSERT(!_snippets.empty());

  if (!_snippets.empty()) {
    TRI_ASSERT(_trx->state()->isDBServer() || _snippets[0]->engineId() == 0);
    // simon: just a hack for AQL_EXECUTEJSON
    if (_trx->state()->isCoordinator()) {  // register coordinator snippets
      TRI_ASSERT(_trx->state()->isCoordinator());
      QueryRegistryFeature::registry()->registerSnippets(_snippets);
    }

    registerQueryInTransactionState();
  }

  _queryProfile->registerInQueryList();
  enterState(QueryExecutionState::ValueType::EXECUTION);

  co_return;
}

auto aql::toString(Query::ExecutionPhase phase) -> std::string_view {
  switch (phase) {
    case Query::ExecutionPhase::INITIALIZE:
      return "INITIALIZE";
    case Query::ExecutionPhase::EXECUTE:
      return "EXECUTE";
    case Query::ExecutionPhase::FINALIZE:
      return "FINALIZE";
  }
  ADB_UNREACHABLE;
}

void Query::toVelocyPack(velocypack::Builder& builder, bool isCurrent,
                         QuerySerializationOptions const& options) const {
  // query state
  auto currentState = std::invoke([&]() {
    if (killed()) {
      return QueryExecutionState::ValueType::KILLED;
    }
    return (isCurrent ? state() : QueryExecutionState::ValueType::FINISHED);
  });

  double elapsed = (isCurrent ? elapsedSince(startTime()) : queryTime());

  double now = TRI_microtime();
  // we calculate the query start timestamp as the current time minus
  // the elapsed time since query start. this is not 100% accurrate, but
  // best effort, and saves us from bookkeeping the start timestamp of the
  // query inside the Query object.
  TRI_ASSERT(now >= elapsed);

  builder.openObject();

  // query id (note: this is always returned as a string)
  builder.add("id", VPackValue(std::to_string(id())));

  // database name
  builder.add("database", VPackValue(vocbase().name()));

  // user
  if (options.includeUser) {
    builder.add("user", VPackValue(user()));
  }
  // query string
  builder.add("query",
              VPackValue(extractQueryString(options.queryStringMaxLength,
                                            options.includeQueryString)));

  // bind parameters
  if (options.includeBindParameters) {
    if (auto b = bindParametersAsBuilder();
        b != nullptr && !b->slice().isNone()) {
      builder.add("bindVars", b->slice());
    } else {
      builder.add("bindVars", velocypack::Slice::emptyObjectSlice());
    }
  } else {
    builder.add("bindVars", velocypack::Slice::emptyObjectSlice());
  }

  // data sources
  if (options.includeDataSources) {
    builder.add("dataSources", VPackValue(VPackValueType::Array));
    for (auto const& ds : collectionNames()) {
      builder.add(VPackValue(ds));
    }
    builder.close();
  }

  // start time
  auto timeString =
      TRI_StringTimeStamp(/*started*/ now - elapsed, Logger::getUseLocalTime());
  builder.add("started", VPackValue(timeString));

  // run time
  builder.add("runTime", VPackValue(elapsed));

  // peak memory usage
  builder.add("peakMemoryUsage", VPackValue(resourceMonitor().peak()));

  // state
  builder.add("state", VPackValue(QueryExecutionState::toString(currentState)));

  if (!isCurrent && !_finishedPlan.isEmpty()) {
    builder.add("plan", _finishedPlan.slice());
  }

  // streaming yes/no?
  builder.add("stream", VPackValue(queryOptions().stream));

  // modification query yes/no?
  // if the query is cached there is no _ast
  if (!_isCached) {
    builder.add("modificationQuery", VPackValue(isModificationQuery()));
  }

#if 0
  // TODO: currently does not work in cluster, as stats in cluster are only
  // updated after the query is removed from the query list.
  // these attributes can be added once the issue is fixed in cluster.
  builder.add("writesExecuted", VPackValue(_execStats.writesExecuted));
  builder.add("writesIgnored", VPackValue(_execStats.writesIgnored));
  builder.add("documentLookups", VPackValue(_execStats.documentLookups));
  builder.add("scannedFull", VPackValue(_execStats.scannedFull));
  builder.add("scannedIndex", VPackValue(_execStats.scannedIndex));
  builder.add("cacheHits", VPackValue(_execStats.cacheHits));
  builder.add("cacheMisses", VPackValue(_execStats.cacheMisses));
  builder.add("filtered", VPackValue(_execStats.filtered));
  builder.add("requests", VPackValue(_execStats.requests));
  builder.add("intermediateCommits",
              VPackValue(_execStats.intermediateCommits));
  builder.add("count", VPackValue(_execStats.count));
#endif

  // number of warnings
  builder.add("warnings", VPackValue(warnings().count()));

  // exit code
  if (options.includeResultCode) {
    // exit code can only be determined if query is fully finished
    builder.add("exitCode", VPackValue(result().errorNumber()));
  }

  builder.close();
}

namespace {
using LimitRows = std::unordered_map<ExecutionNode const*, uint64_t>;

// data rows of LIMIT blocks
template<typename Snippets>
LimitRows collectLimitRows(Snippets const& snippets) {
  LimitRows rows;
  for (auto const& snippet : snippets) {
    snippet->forEveryBlock([&](ExecutionBlock const& block) {
      if (block.getPlanNode()->getType() == ExecutionNode::LIMIT) {
        rows[block.getPlanNode()] = block.items();
      }
    });
  }
  return rows;
}

bool insideSubquery(ExecutionNode const* node) {
  int depth = 0;
  for (auto const* p = node->getFirstParent(); p != nullptr;
       p = p->getFirstParent()) {
    if (p->getType() == ExecutionNode::SUBQUERY_START) {
      ++depth;
    } else if (p->getType() == ExecutionNode::SUBQUERY_END && depth-- == 0) {
      return true;
    }
  }
  return false;
}

// whether a full LIMIT right above the node may have stopped it early
// TODO: attribute LIMITs inside subqueries and behind SORT or COLLECT
bool stoppedByLimit(ExecutionNode const* node, LimitRows const& limitRows) {
  for (auto const* p = node->getFirstParent(); p != nullptr;
       p = p->getFirstParent()) {
    switch (p->getType()) {
      case ExecutionNode::LIMIT: {
        auto const* limit = ExecutionNode::castTo<LimitNode const*>(p);
        auto it = limitRows.find(p);
        return !limit->fullCount() && it != limitRows.end() &&
               it->second >= limit->limit() && !insideSubquery(p);
      }
      case ExecutionNode::SORT:
      case ExecutionNode::COLLECT:
      case ExecutionNode::SUBQUERY_START:
      case ExecutionNode::SUBQUERY_END:
        return false;
      default:
        break;
    }
  }
  return false;
}
}  // namespace

std::string const& Query::planHash() const {
  if (!_planHash.has_value()) {
    _planHash.emplace();
    if (!_executedPlan.isNone()) {
      *_planHash = ExecutionPlan::fingerprintString(
          ExecutionPlan::fingerprint(_executedPlan.slice()));
    }
  }
  return *_planHash;
}

namespace {
// replace $<id> outside string values with the variable name
std::string withVariableNames(std::string_view text, VarSet const& vars) {
  std::string out;
  bool inString = false;
  for (size_t i = 0; i < text.size(); ++i) {
    char const c = text[i];
    if (inString) {
      out.push_back(c);
      if (c == '\\') {
        if (i + 1 < text.size()) {
          out.push_back(text[++i]);
        }
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }
    inString = c == '"';
    // $<id> after a dot is an attribute name
    if (c == '$' && (i == 0 || text[i - 1] != '.')) {
      size_t end = i + 1;
      while (end < text.size() && absl::ascii_isdigit(text[end])) {
        ++end;
      }
      uint64_t id = 0;
      Variable const* named = nullptr;
      if (absl::SimpleAtoi(text.substr(i + 1, end - i - 1), &id)) {
        for (auto const* var : vars) {
          if (var->id == id) {
            named = var;
          }
        }
      }
      if (named != nullptr) {
        out.append(named->name);
        i = end - 1;
        continue;
      }
    }
    out.push_back(c);
  }
  return out;
}

// explain text, cut to keep entries small
void addText(velocypack::Builder& b, std::string_view key,
             AstNode const* node) {
  constexpr size_t kMaxLength = 256;
  std::string raw;
  try {
    node->stringify(raw, /*failIfLong*/ true);
  } catch (...) {
    return;
  }
  VarSet vars;
  Ast::getReferencedVariables(node, vars);
  // names are short, so twice the limit is enough to name before cutting
  bool const trimmed = raw.size() > 2 * kMaxLength;
  std::string text = withVariableNames(
      std::string_view(raw).substr(0, 2 * kMaxLength), vars);
  if (trimmed || text.size() > kMaxLength) {
    // cut at a character boundary
    size_t cut = std::min(kMaxLength, text.size());
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    text.resize(cut);
    text.append("...");
  }
  b.add(key, VPackValue(text));
}
}  // namespace

namespace {
// compare a node's rows to its estimate, skip cluster plumbing nodes
bool isMisestimated(ExecutionNode const* node, uint64_t produced,
                    double factor) {
  switch (node->getType()) {
    case ExecutionNode::REMOTE:
    case ExecutionNode::SCATTER:
    case ExecutionNode::DISTRIBUTE:
    case ExecutionNode::MUTEX:
      return false;
    default:
      break;
  }
  if (factor <= 0.0 || !node->hasCostEstimate()) {
    return false;
  }
  uint64_t const estimated = node->getCost().estimatedNrItems;
  return static_cast<double>(std::max(estimated, produced)) >
         factor * static_cast<double>(
                      std::max<uint64_t>(std::min(estimated, produced), 1));
}
}  // namespace

void Query::reportMisestimated(std::string& misestimated,
                               QuerySerializationOptions const& options) const {
  double const factor = queryOptions().misestimateFactor;
  // name collections only when the query text or data sources are tracked
  bool const withCollections =
      options.includeQueryString || options.includeDataSources;
  auto const limitRows = collectLimitRows(_snippets);
  for (auto const& snippet : _snippets) {
    snippet->forEveryBlock([&](ExecutionBlock const& block) {
      ExecutionNode const* node = block.getPlanNode();
      uint64_t const produced = block.items();
      if (!isMisestimated(node, produced, factor)) {
        return;
      }
      uint64_t const estimated = node->getCost().estimatedNrItems;
      // report it, marked limited
      bool const limited =
          produced < estimated && stoppedByLimit(node, limitRows);
      absl::StrAppend(&misestimated, misestimated.empty() ? "" : ", ",
                      node->id().id(), " ", node->getTypeString());
      if (auto const* accessing =
              dynamic_cast<CollectionAccessingNode const*>(node);
          withCollections && accessing != nullptr &&
          accessing->collection() != nullptr) {
        absl::StrAppend(&misestimated, " ", accessing->collection()->name());
      }
      absl::StrAppend(&misestimated, " ", estimated, "/", produced,
                      limited ? " limited" : "");
    });
  }
}

// short keys keep stored entries small
void Query::reportPlan(bool blocksDone,
                       QuerySerializationOptions const& options) {
  double const factor = queryOptions().misestimateFactor;
  // texts only when the query text and bind values are tracked
  bool const withTexts =
      options.includeQueryString && options.includeBindParameters;
  bool const withCollections =
      options.includeQueryString || options.includeDataSources;
  // a killed query may still be running, so read no counters then
  auto const limitRows = blocksDone ? collectLimitRows(_snippets) : LimitRows{};
  auto& b = _finishedPlan;
  b.clear();
  b.openObject();
  if (!planHash().empty()) {
    b.add("hash", VPackValue(planHash()));
    auto plan = _executedPlan.slice();
    if (auto cost = plan.get("estimatedCost"); cost.isNumber()) {
      b.add("cost", cost);
    }
    if (auto rules = plan.get("rules"); rules.isArray()) {
      b.add("rules", rules);
    }
  }
  b.add(VPackValue("nodes"));
  b.openArray();
  for (auto const& snippet : _snippets) {
    if (!blocksDone) {
      break;
    }
    snippet->forEveryBlock([&](ExecutionBlock const& block) {
      ExecutionNode const* node = block.getPlanNode();
      VPackObjectBuilder guard(&b);
      b.add("id", VPackValue(node->id().id()));
      std::string_view type = node->getTypeString();
      if (type.ends_with("Node")) {
        type.remove_suffix(4);
      }
      b.add("t", VPackValue(type));
      {
        VPackArrayBuilder deps(&b, "d");
        for (auto const* dep : node->getDependencies()) {
          b.add(VPackValue(dep->id().id()));
        }
      }
      if (auto const* accessing =
              dynamic_cast<CollectionAccessingNode const*>(node);
          withCollections && accessing != nullptr &&
          accessing->collection() != nullptr) {
        b.add("c", VPackValue(accessing->collection()->name()));
      }
      if (withTexts && node->getType() == ExecutionNode::CALCULATION) {
        addText(b, "x",
                ExecutionNode::castTo<CalculationNode const*>(node)
                    ->expression()
                    ->node());
      } else if (auto const* producing =
                     dynamic_cast<DocumentProducingNode const*>(node);
                 withTexts && producing != nullptr && producing->hasFilter()) {
        addText(b, "x", producing->filter()->node());
      }
      if (node->getType() == ExecutionNode::INDEX) {
        auto const* indexNode = ExecutionNode::castTo<IndexNode const*>(node);
        if (auto const* condition = indexNode->condition();
            withTexts && condition != nullptr && condition->root() != nullptr) {
          addText(b, "ixc", condition->root());
        }
        VPackArrayBuilder indexes(&b, "ix");
        for (auto const& index : indexNode->getIndexes()) {
          VPackObjectBuilder entry(&b);
          b.add("t", VPackValue(index->oldtypeName()));
          // an index name can tell the collection
          if (withCollections) {
            b.add("n", VPackValue(index->name()));
            VPackArrayBuilder fields(&b, "f");
            for (auto const& field : index->fields()) {
              std::string name;
              TRI_AttributeNamesToString(field, name);
              b.add(VPackValue(name));
            }
          }
          if (index->hasSelectivityEstimate()) {
            b.add("s", VPackValue(index->selectivityEstimate()));
          }
        }
      }
      if (!node->hasCostEstimate()) {
        return;
      }
      uint64_t const estimated = node->getCost().estimatedNrItems;
      b.add("e", VPackValue(estimated));
      if (factor <= 0.0) {
        return;
      }
      uint64_t const produced = block.items();
      b.add("a", VPackValue(produced));
      if (isMisestimated(node, produced, factor)) {
        b.add("m", VPackValue(true));
        if (produced < estimated && stoppedByLimit(node, limitRows)) {
          b.add("l", VPackValue(true));
        }
      }
    });
  }
  b.close();
  b.close();
}

void Query::logMisestimated(QuerySerializationOptions const& options,
                            std::string_view nodes) const {
  std::string bindParameters;
  if (options.includeBindParameters) {
    stringifyBindParameters(bindParameters,
                            ", bind vars: ", options.queryStringMaxLength);
  }
  // query text last, so a cut message keeps the rest
  LOG_TOPIC("8bcf1", WARN, Logger::QUERIES)
      << "misestimated query: [" << nodes << "]"
      << (planHash().empty() ? "" : ", planhash: ") << planHash()
      << ", database: " << vocbase().name() << ", user: " << user()
      << ", id: " << id() << ", token: QRY" << id() << bindParameters
      << ", took: " << Logger::FIXED(queryTime()) << " s, query: '"
      << extractQueryString(options.queryStringMaxLength,
                            options.includeQueryString)
      << "'";
}

void Query::logSlow(QuerySerializationOptions const& options,
                    std::string_view misestimated) const {
  auto buildBindParameters = [&]() {
    std::string bindParameters;
    if (options.includeBindParameters) {
      // also log bind variables
      stringifyBindParameters(bindParameters,
                              ", bind vars: ", options.queryStringMaxLength);
    }
    return bindParameters;
  };

  auto buildDataSources = [&]() {
    std::string dataSources;
    if (options.includeDataSources) {
      stringifyDataSources(dataSources, ", data sources: ");
    }
    return dataSources;
  };

  LOG_TOPIC("8bcee", WARN, Logger::QUERIES)
      << "slow " << (queryOptions().stream ? "streaming " : "") << "query: '"
      << extractQueryString(options.queryStringMaxLength,
                            options.includeQueryString)
      << "'" << buildBindParameters() << buildDataSources()
      << ", database: " << vocbase().name() << ", user: " << user()
      << ", id: " << id() << ", token: QRY" << id()
      << ", peak memory usage: " << resourceMonitor().peak()
      << ", exit code: " << result().errorNumber()
      << ", took: " << Logger::FIXED(queryTime()) << " s"
      << (planHash().empty() ? "" : ", planhash: ") << planHash()
      << (misestimated.empty() ? "" : ", misestimated: [") << misestimated
      << (misestimated.empty() ? "" : "]");
}

std::function<void(velocypack::Builder&)>
Query::buildSerializeQueryDataCallback(
    Query::CollectionSerializationFlags flags) const {
  return [flags, this](velocypack::Builder& builder) {
    // set up collections
    TRI_ASSERT(builder.isOpenObject());
    builder.add(VPackValue("collections"));
    collections().toVelocyPack(
        builder,
        /*filter*/ [flags, this](std::string const& name, Collection const&) {
          // exclude collections without names or with names that are just
          // ids
          if (name.empty()) {
            return false;
          }
          if (!flags.includeNumericIds &&
              (name.front() >= '0' && name.front() <= '9')) {
            // exclude numeric collection ids from the serialization.
            return false;
          }
          if (!flags.includeViews &&
              this->resolver().getCollection(name) == nullptr) {
            // collection does not exist. probably a view.
            return false;
          }
          return true;
        });
    // Views separately, if requested:
    if (flags.includeViewsSeparately) {
      builder.add(VPackValue("views"));
      collections().toVelocyPack(
          builder,
          /*filter*/ [flags, this](std::string const& name, Collection const&) {
            if (name.empty()) {
              return false;
            }
            if (!flags.includeNumericIds &&
                (name.front() >= '0' && name.front() <= '9')) {
              // exclude numeric collection ids from the serialization.
              return false;
            }
            return this->resolver().getView(name) != nullptr;
          });
    }

    // set up variables
    TRI_ASSERT(builder.isOpenObject());
    builder.add(VPackValue("variables"));
    _ast->variables()->toVelocyPack(builder);

    builder.add("isModificationQuery",
                VPackValue(_ast->containsModificationNode()));
  };
}
