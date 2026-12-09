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

#include "Basics/AttributeNameParser.h"
#include "Indexes/Index.h"
#include "RocksDBEngine/RocksDBCuckooIndexEstimator.h"
#include "RocksDBEngine/RocksDBKeyBounds.h"
#include "RocksDBEngine/RocksDBTransactionState.h"
#include "StorageEngine/TruncateGuard.h"
#include "VocBase/Identifiers/IndexId.h"

#include <rocksdb/status.h>
#include <rocksdb/slice.h>

#include <atomic>
#include <memory>
#include <mutex>

namespace rocksdb {
class Comparator;
class ColumnFamilyHandle;
class Iterator;
class WriteBatch;
}  // namespace rocksdb

namespace arangodb {
namespace cache {
class Cache;
class Manager;
}  // namespace cache

class LogicalCollection;
struct IndexCommonProperties;
class RocksDBEngine;
class RocksDBMethods;
struct OperationOptions;

class RocksDBIndex : public Index {
 protected:
  // This is the number of distinct elements the index estimator can reliably
  // store
  // This correlates directly with the memory of the estimator:
  // memory == ESTIMATOR_SIZE * 6 bytes.
  // note: if this is ever adjusted, it will break the stored estimator data!
  static constexpr uint64_t ESTIMATOR_SIZE = 4096;

 public:
  ~RocksDBIndex();
  void toVelocyPackFigures(velocypack::Builder& builder) const override;

  /// @brief return a VelocyPack representation of the index
  void toVelocyPack(
      velocypack::Builder& builder,
      std::underlying_type<Index::Serialize>::type) const override;

  uint64_t objectId() const noexcept { return _objectId; }

  /// @brief if true this index should not be shown externally
  virtual bool isHidden() const override {
    return false;  // do not generally hide indexes
  }

  size_t memory() const override;

  Result drop() override;

  virtual ResultT<TruncateGuard> truncateBegin(rocksdb::WriteBatch& batch);
  virtual void truncateCommit(TruncateGuard&& guard, TRI_voc_tick_t tick,
                              transaction::Methods* trx);

  void load() override;
  void unload() override;

  /// compact the index, should reduce read amplification
  void compact();

  void setCacheEnabled(bool enable) noexcept;

  void setupCache();
  void destroyCache() noexcept;

  /// @brief Called before the index is persisted during creation.
  /// Allows indexes to validate existing documents in the collection.
  /// Default implementation is a no-op.
  virtual Result prepareIndex(std::unique_ptr<rocksdb::Iterator> it,
                              rocksdb::Slice upper, RocksDBMethods* methods);

  /// @brief Checks that the document can be indexed, independent of the
  /// index contents. Default implementation accepts every document.
  virtual Result validateDocument(velocypack::Slice doc) const;

  /// performs a preflight check for an insert operation, not carrying out any
  /// modifications to the index.
  /// the default implementation does nothing. indexes can override this and
  /// perform useful checks (uniqueness checks etc.) here
  virtual Result checkInsert(transaction::Methods& trx, RocksDBMethods* methods,
                             LocalDocumentId documentId,
                             arangodb::velocypack::Slice doc,
                             OperationOptions const& options);

  /// performs a preflight check for an update/replace operation, not carrying
  /// out any modifications to the index. the default implementation does
  /// nothing. indexes can override this and perform useful checks (uniqueness
  /// checks etc.) here
  virtual Result checkReplace(transaction::Methods& trx,
                              RocksDBMethods* methods,
                              LocalDocumentId documentId,
                              arangodb::velocypack::Slice doc,
                              OperationOptions const& options);

  /// insert index elements into the specified write batch.
  virtual Result insert(transaction::Methods& trx, RocksDBMethods* methods,
                        LocalDocumentId documentId,
                        arangodb::velocypack::Slice doc,
                        OperationOptions const& options,
                        bool performChecks) = 0;

  /// remove index elements and put it in the specified write batch.
  virtual Result remove(transaction::Methods& trx, RocksDBMethods* methods,
                        LocalDocumentId documentId,
                        arangodb::velocypack::Slice doc,
                        OperationOptions const& options) = 0;

  virtual Result update(transaction::Methods& trx, RocksDBMethods* methods,
                        LocalDocumentId oldDocumentId,
                        arangodb::velocypack::Slice oldDoc,
                        LocalDocumentId newDocumentId, velocypack::Slice newDoc,
                        OperationOptions const& options, bool performChecks);

  virtual void refillCache(transaction::Methods& trx,
                           std::vector<std::string> const& keys);

  rocksdb::ColumnFamilyHandle* columnFamily() const { return _cf; }

  rocksdb::Comparator const* comparator() const;

  RocksDBKeyBounds getBounds(std::uint64_t objectId) const {
    return RocksDBIndex::getBounds(type(), objectId, _unique);
  }

  RocksDBKeyBounds getBounds() const { return getBounds(_objectId); }

  static RocksDBKeyBounds getBounds(IndexType type, uint64_t objectId,
                                    bool unique);

  /// @brief get index estimator, optional
  virtual RocksDBCuckooIndexEstimatorType* estimator();
  virtual void setEstimator(std::unique_ptr<RocksDBCuckooIndexEstimatorType>);
  virtual void recalculateEstimates();

 protected:
  RocksDBIndex(IndexId id, LogicalCollection& collection,
               std::string const& name,
               std::vector<std::vector<arangodb::basics::AttributeName>> const&
                   attributes,
               bool unique, bool sparse, rocksdb::ColumnFamilyHandle* cf,
               uint64_t objectId, bool useCache, cache::Manager* cacheManager,
               RocksDBEngine& engine);

  RocksDBIndex(IndexId id, LogicalCollection& collection,
               arangodb::velocypack::Slice info,
               rocksdb::ColumnFamilyHandle* cf, bool useCache,
               cache::Manager* cacheManager, RocksDBEngine& engine);

  RocksDBIndex(LogicalCollection& collection,
               IndexCommonProperties const& common,
               rocksdb::ColumnFamilyHandle* cf, bool useCache,
               cache::Manager* cacheManager, RocksDBEngine& engine);

  // note: this can return a nullptr. the caller has to check the result
  std::shared_ptr<cache::Cache> useCache() const noexcept;

  bool canWarmup() const noexcept override;

  virtual std::shared_ptr<cache::Cache> makeCache() const;

  bool invalidateCacheEntry(char const* data, std::size_t len);

  bool invalidateCacheEntry(std::string_view ref) {
    return invalidateCacheEntry(ref.data(), ref.size());
  }

  bool invalidateCacheEntry(rocksdb::Slice ref) {
    return invalidateCacheEntry(ref.data(), ref.size());
  }

  rocksdb::ColumnFamilyHandle* _cf;

  // we have to store the cacheManager's pointer here because the
  // vocbase might already be destroyed at the time the destructor is executed
  cache::Manager* _cacheManager;

  // user-side request for caching. will effectively be followed only if
  // _cacheManager != nullptr.
  std::atomic_bool _cacheEnabled;

  // we have to store references to the engine because the
  // vocbase might already be destroyed at the time the destructor is executed
  RocksDBEngine& _engine;

 private:
  uint64_t const _objectId;

  // the actual cache object. can be a nullptr, and can only be set if
  // _cacheManager != nullptr.
  // access only with std::atomic_load|store_explicit()!
  mutable std::shared_ptr<cache::Cache> _cache;
};
}  // namespace arangodb
