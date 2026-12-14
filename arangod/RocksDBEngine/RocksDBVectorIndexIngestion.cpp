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

#include "RocksDBEngine/RocksDBVectorIndexIngestion.h"

#include "Basics/BoundedChannel.h"
#include "Basics/debugging.h"
#include "Basics/Exceptions.h"
#include "Basics/voc-errors.h"
#include "Logger/LogMacros.h"
#include "RocksDBEngine/RocksDBCommon.h"
#include "RocksDBEngine/RocksDBKey.h"
#include "RocksDBEngine/RocksDBTypes.h"
#include "RocksDBEngine/RocksDBValue.h"
#include "RocksDBEngine/RocksDBVectorIndex.h"
#include "RocksDBEngine/RocksDBVectorIndexBuilder.h"
#include "Transaction/Helpers.h"
#include "VectorIndex/Definition.h"
#include "VocBase/Identifiers/LocalDocumentId.h"
#include "VocBase/LogicalCollection.h"

#include <rocksdb/db.h>
#include <rocksdb/write_batch.h>
#include <velocypack/SharedSlice.h>
#include <velocypack/Slice.h>

#include <faiss/IndexIVF.h>
#include <faiss/utils/distances.h>

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>
#include <tuple>
#include <vector>

namespace arangodb::vector {

Result ingestVectors(RocksDBVectorIndex& index, rocksdb::DB* rootDB,
                     std::unique_ptr<rocksdb::Iterator> documentIterator,
                     std::stop_token stopToken) {
#ifdef ARANGODB_ENABLE_FAILURE_TESTS
  while (TRI_ShouldFailDebugging("RocksDBVectorIndex::pauseDuringIngestion")) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
#endif

  auto const& definition = index.getDefinition();
  auto const dim = definition.dimension;
  auto const& fields = index.fields();
  auto const hasStored = index.hasStoredValues();
  auto const& stored = index.storedValues();
  auto const faissIndex = index.faissIndex();
  auto* cf = index.columnFamily();
  auto const oid = index.objectId();
  auto const formatVersion = index.formatVersion();
  if (formatVersion == FormatVersion::kV3) {
    return {TRI_ERROR_NOT_IMPLEMENTED,
            "packed list vector index storage is not implemented yet"};
  }

  auto const shardName = index.collection().name();
  auto const indexId = index.id().id();

  struct DocumentVectors {
    std::vector<LocalDocumentId> docIds;
    std::vector<float> vectors;
    std::vector<velocypack::SharedSlice> storedValues;
  };

  struct EncodedVectors {
    std::vector<LocalDocumentId> docIds;
    std::unique_ptr<faiss::idx_t[]> lists;
    std::unique_ptr<uint8_t[]> codes;
    std::vector<velocypack::SharedSlice> storedValues;
  };

  struct BlockCounters {
    std::atomic<uint64_t> readProduceBlocked{0};
    std::atomic<uint64_t> encodeProduceBlocked{0};
    std::atomic<uint64_t> encodeConsumeBlocked{0};
    std::atomic<uint64_t> writeConsumeBlocked{0};
  } counters;

  BoundedChannel<DocumentVectors> documentChannel{5};
  BoundedChannel<EncodedVectors> encodedChannel{5};

  constexpr auto numReaders = 1;
  constexpr auto numEncoders = 8;
  constexpr auto numWriters = 2;

  constexpr auto documentPerBatch = 8000;

  std::atomic<std::size_t> countBatches{0};
  std::atomic<std::size_t> countDocuments{0};

  std::atomic<bool> hasError{false};
  Result firstError;

  std::stop_callback stopCb(stopToken, [&] {
    if (hasError.exchange(true) == false) {
      firstError =
          Result{TRI_ERROR_ARANGO_DATA_SOURCE_NOT_FOUND, "ingestion aborted"};
    }
    documentChannel.stop();
    encodedChannel.stop();
  });

  auto setResult = [&](Result result) {
    if (result.fail()) {
      if (hasError.exchange(true) == false) {
        firstError = std::move(result);
      }
    }
  };

  auto errorExceptionHandler = [&](auto&& fn) noexcept {
    try {
      auto constexpr returnsResult = requires {
        { fn() } -> std::convertible_to<Result>;
      };

      if constexpr (returnsResult) {
        setResult(fn());
      } else {
        fn();
      }
    } catch (basics::Exception const& e) {
      setResult({e.code(), e.message()});
    } catch (std::exception const& e) {
      setResult({TRI_ERROR_INTERNAL, e.what()});
    }
  };

  auto readDocuments = [&] {
    static_assert(numReaders == 1,
                  "this code is not prepared for multiple reads");

    errorExceptionHandler([&] {
      BoundedChannelProducerGuard guard(documentChannel);

      auto const prepareBatch = [&] {
        auto batch = std::make_unique<DocumentVectors>();
        batch->docIds.reserve(documentPerBatch);
        batch->vectors.reserve(documentPerBatch * dim);
        if (hasStored) {
          batch->storedValues.reserve(documentPerBatch);
        }
        return batch;
      };

      std::unique_ptr<DocumentVectors> batch = prepareBatch();
      while (documentIterator->Valid() && not hasError.load()) {
        LocalDocumentId docId = RocksDBKey::documentId(documentIterator->key());
        VPackSlice doc = RocksDBValue::data(documentIterator->value());
        if (auto const res =
                readDocumentVectorData(doc, fields, dim, batch->vectors);
            res.fail()) {
          if (res.is(TRI_ERROR_BAD_PARAMETER) && index.sparse()) {
            documentIterator->Next();
            continue;
          }
          THROW_ARANGO_EXCEPTION_MESSAGE(res.errorNumber(), res.errorMessage());
        }
        batch->docIds.push_back(docId);
        if (hasStored) {
          auto const extractedAttributeValues =
              transaction::extractAttributeValues(stored, doc, true);
          batch->storedValues.push_back(
              extractedAttributeValues->sharedSlice());
        }

        documentIterator->Next();
        if (batch->docIds.size() == documentPerBatch) {
          if (definition.metric == SimilarityMetric::kCosine) {
            faiss::fvec_renorm_L2(dim, batch->docIds.size(),
                                  batch->vectors.data());
          }
          auto [shouldStop, blocked] = documentChannel.push(std::move(batch));
          counters.readProduceBlocked.fetch_add(blocked,
                                                std::memory_order_relaxed);

          if (shouldStop) {
            return;
          }
          batch = prepareBatch();
        }
      }

      if (batch && !batch->docIds.empty()) {
        if (definition.metric == SimilarityMetric::kCosine) {
          faiss::fvec_renorm_L2(dim, batch->docIds.size(),
                                batch->vectors.data());
        }
        std::ignore = documentChannel.push(std::move(batch));
      }
    });
  };

  auto encodeVectors = [&]() {
    BoundedChannelProducerGuard guard(encodedChannel);
    while (true) {
      auto [item, blocked] = documentChannel.pop();
      if (item == nullptr) {
        return;
      }

      bool shouldStop = false;
      errorExceptionHandler([&] {
        counters.encodeConsumeBlocked.fetch_add(blocked,
                                                std::memory_order_relaxed);
        auto n = item->docIds.size();
        countBatches += 1;
        countDocuments += n;

        float* x = item->vectors.data();
        std::unique_ptr<faiss::idx_t[]> coarse_idx(new faiss::idx_t[n]);
        faissIndex->quantizer->assign(n, x, coarse_idx.get());
        auto code_size = faissIndex->code_size;
        std::unique_ptr<uint8_t[]> flat_codes(new uint8_t[n * code_size]);

        // TODO: since we only use IVTFlat this is just copying the data.
        //  Probably we want to use some PQ encoding later on.
        faissIndex->encode_vectors(n, x, coarse_idx.get(), flat_codes.get());

        auto encoded = std::make_unique<EncodedVectors>();
        encoded->docIds = std::move(item->docIds);
        encoded->lists = std::move(coarse_idx);
        encoded->codes = std::move(flat_codes);
        encoded->storedValues = std::move(item->storedValues);

        LOG_TOPIC("e168b", INFO, Logger::ENGINES)
            << "[shard=" << shardName << ", index=" << indexId << "] "
            << "ENCODE encoded " << encoded->docIds.size()
            << " vectors, code size: " << code_size;
        bool pushBlocked = false;
        std::tie(shouldStop, pushBlocked) =
            encodedChannel.push(std::move(encoded));
        counters.encodeProduceBlocked.fetch_add(pushBlocked,
                                                std::memory_order_relaxed);
      });
      if (shouldStop) {
        break;
      }
    }
  };

  using MakeValueFn =
      RocksDBValue (*)(EncodedVectors&, size_t k, size_t codeSize);
  auto const makeValue = std::invoke([&]() -> MakeValueFn {
    if (!hasStored) {
      return [](EncodedVectors& item, size_t k, size_t codeSize) {
        auto* ptr = item.codes.get() + k * codeSize;
        return RocksDBValue::VectorIndexValue(ptr, codeSize);
      };
    } else if (formatVersion == FormatVersion::kV2) {
      return [](EncodedVectors& item, size_t k, size_t codeSize) {
        auto* ptr = item.codes.get() + k * codeSize;
        return RocksDBValue::VectorIndexValueV2(ptr, codeSize,
                                                item.storedValues[k]);
      };
    } else {
      return [](EncodedVectors& item, size_t k, size_t codeSize) {
        auto* ptr = item.codes.get() + k * codeSize;
        RocksDBVectorIndexEntryValue v;
        v.encodedValue = std::vector<uint8_t>(ptr, ptr + codeSize);
        v.storedValues = std::move(item.storedValues[k]);
        return RocksDBValue::VectorIndexValueV1(v);
      };
    }
  });

  auto writeDocuments = [&, codeSize = faissIndex->code_size] {
    rocksdb::WriteBatch batch;
    while (true) {
      auto [item, blocked] = encodedChannel.pop();
      if (item == nullptr) {
        break;
      }

      errorExceptionHandler([&] {
        counters.writeConsumeBlocked.fetch_add(blocked,
                                               std::memory_order_relaxed);
        batch.Clear();

        RocksDBKey key;
        rocksdb::Status status;

        for (size_t k = 0; k < item->docIds.size(); k++) {
          key.constructVectorIndexValue(oid, item->lists[k], item->docIds[k]);

          auto const value = makeValue(*item, k, codeSize);

          status = batch.Put(cf, key.string(), value.string());
          if (not status.ok()) {
            THROW_ARANGO_EXCEPTION(rocksutils::convertStatus(status));
          }
        }

        rocksdb::WriteOptions wo;
        status = rootDB->Write(wo, &batch);
        if (not status.ok()) {
          THROW_ARANGO_EXCEPTION(rocksutils::convertStatus(status));
        }
      });
    }
  };

  std::vector<std::jthread> threads;

  auto startNThreads = [&](auto& func, size_t n) {
    for (size_t k = 0; k < n; k++) {
      threads.emplace_back(func);
    }
  };

  LOG_TOPIC("71c45", INFO, Logger::ENGINES)
      << "[shard=" << shardName << ", index=" << indexId << "] "
      << "Ingesting vectors into index on a fast path. Threads: num-readers="
      << numReaders << " num-encoders=" << numEncoders
      << " numWriters=" << numWriters;

  startNThreads(readDocuments, numReaders);
  startNThreads(encodeVectors, numEncoders);
  startNThreads(writeDocuments, numWriters);

  threads.clear();

  if (firstError.ok()) {
    LOG_TOPIC("41658", INFO, Logger::ENGINES)
        << "[shard=" << shardName << ", index=" << indexId << "] "
        << "Ingestion done. Encoded " << countDocuments << " vectors in "
        << countBatches
        << " batches. Pipeline skew: " << counters.readProduceBlocked << " "
        << counters.encodeConsumeBlocked << " " << counters.encodeProduceBlocked
        << " " << counters.writeConsumeBlocked;
  } else {
    LOG_TOPIC("96a80", ERR, Logger::ENGINES)
        << "[shard=" << shardName << ", index=" << indexId << "] "
        << "Ingestion failed: " << firstError;
  }

  return firstError;
}
}  // namespace arangodb::vector
