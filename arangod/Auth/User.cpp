////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2025 ArangoDB GmbH, Cologne, Germany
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

#include "Auth/User.h"
#include "Basics/ScopeGuard.h"
#include "Basics/StaticStrings.h"
#include "Basics/StringBuffer.h"
#include "Basics/StringUtils.h"
#include "Basics/VelocyPackHelper.h"
#include "Basics/system-functions.h"
#include "Basics/tri-strings.h"
#include "Basics/tryEmplaceHelper.h"
#include "GeneralServer/GeneralServerFeature.h"
#include "Logger/LogMacros.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"
#include "Ssl/SslInterface.h"
#include "Transaction/Helpers.h"
#include "VocBase/LogicalCollection.h"
#include "VocBase/Methods/Collections.h"

#include <absl/strings/str_join.h>
#include <velocypack/Iterator.h>

#include <string_view>
#include <vector>

using namespace arangodb;
using namespace arangodb::basics;
using namespace arangodb::rest;

// create a hash in _outHash_ given a method like "sha1" and an input string.
static ErrorCode HexHashFromData(std::string_view hashMethod,
                                 std::string const& str, std::string& outHash) {
  // maximum length is 64 bytes for SHA512
  char buffer[64];
  size_t cryptedLength;

  if (hashMethod == "sha1") {
    LOG_TOPIC("4c13c", WARN, arangodb::Logger::AUTHENTICATION)
        << "SHA1 should be retired, it will be deprecated in one of the future "
           "releases";
    arangodb::rest::SslInterface::sslSHA1(str.data(), str.size(), &buffer[0]);
    cryptedLength = 20;
  } else if (hashMethod == "sha512") {
    arangodb::rest::SslInterface::sslSHA512(str.data(), str.size(), &buffer[0]);
    cryptedLength = 64;
  } else if (hashMethod == "sha384") {
    arangodb::rest::SslInterface::sslSHA384(str.data(), str.size(), &buffer[0]);
    cryptedLength = 48;
  } else if (hashMethod == "sha256") {
    arangodb::rest::SslInterface::sslSHA256(str.data(), str.size(), &buffer[0]);
    cryptedLength = 32;
  } else if (hashMethod == "sha224") {
    LOG_TOPIC("5c13c", WARN, arangodb::Logger::AUTHENTICATION)
        << "SHA224 should be retired, it will be deprecated in one of the "
           "future releases";
    arangodb::rest::SslInterface::sslSHA224(str.data(), str.size(), &buffer[0]);
    cryptedLength = 28;
  } else if (hashMethod == "md5") {
    LOG_TOPIC("6c13c", ERR, arangodb::Logger::AUTHENTICATION)
        << "MD5 is deprecated and cannot not be used anymore!";
    return TRI_ERROR_BAD_PARAMETER;
  } else {
    // invalid algorithm...
    LOG_TOPIC("3c13c", DEBUG, arangodb::Logger::AUTHENTICATION)
        << "invalid algorithm for hexHashFromData: " << hashMethod;
    return TRI_ERROR_BAD_PARAMETER;
  }

  TRI_ASSERT(cryptedLength > 0);

  outHash = basics::StringUtils::encodeHex(&buffer[0], cryptedLength);

  return TRI_ERROR_NO_ERROR;
}

static void AddAuthLevel(VPackBuilder& builder, auth::Level lvl) {
  if (lvl == auth::Level::RW) {
    builder.add("read", VPackValue(true));
    builder.add("write", VPackValue(true));
  } else if (lvl == auth::Level::RO) {
    builder.add("read", VPackValue(true));
    builder.add("write", VPackValue(false));
  } else if (lvl == auth::Level::NONE) {
    builder.add("read", VPackValue(false));
    builder.add("write", VPackValue(false));
  } else if (lvl == auth::Level::UNDEFINED) {
    builder.add("undefined", VPackValue(true));
  }
}

static auth::Level AuthLevelFromSlice(VPackSlice slice) {
  TRI_ASSERT(slice.isObject());
  VPackSlice v = slice.get("write");
  if (v.isBool() && v.isTrue()) {
    return auth::Level::RW;
  }
  v = slice.get("read");
  if (v.isBool() && v.isTrue()) {
    return auth::Level::RO;
  }
  v = slice.get("undefined");
  if (v.isBool() && v.isTrue()) {
    return auth::Level::UNDEFINED;
  }
  return auth::Level::NONE;
}

// ============= static ==================

auth::User auth::User::newUser(std::string const& user,
                               std::string const& password) {
  auth::User entry("", RevisionId::none());
  entry._active = true;

  entry._username = user;
  entry._passwordMethod = "sha256";

  auto rand = SslInterface::sslRandBytes(16);
  if (!rand.has_value()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL,
                                   "Could not generate random data");
  }
  std::string const salt = StringUtils::encodeHex(rand.value());
  std::string hash;
  auto res = HexHashFromData("sha256", salt + password, hash);
  if (res != TRI_ERROR_NO_ERROR) {
    THROW_ARANGO_EXCEPTION_MESSAGE(res,
                                   "Could not calculate hex-hash from data");
  }

  entry._passwordSalt = salt;
  entry._passwordHash = hash;

  // build authentication entry
  return entry;
}

void auth::User::fromDocumentDatabases(auth::User& entry,
                                       VPackSlice const& databasesSlice,
                                       VPackSlice const& userSlice) {
  for (auto const& obj : VPackObjectIterator(databasesSlice)) {
    std::string const dbName = obj.key.copyString();

    if (obj.value.isObject()) {
      auth::Level databaseAuth = auth::Level::NONE;

      auto const permissionsSlice = obj.value.get("permissions");

      if (permissionsSlice.isObject()) {
        databaseAuth = AuthLevelFromSlice(permissionsSlice);
      }

      try {
        entry.grantDatabase(dbName, databaseAuth);
      } catch (arangodb::basics::Exception const& e) {
        LOG_TOPIC("a01a9", DEBUG, Logger::AUTHENTICATION) << e.message();
      }

      VPackSlice collectionsSlice = obj.value.get("collections");

      if (collectionsSlice.isObject()) {
        for (auto collection : VPackObjectIterator(collectionsSlice)) {
          std::string const cName = collection.key.copyString();
          auto const collPerSlice = collection.value.get("permissions");

          if (collPerSlice.isObject()) {
            try {
              entry.grantCollection(dbName, cName,
                                    AuthLevelFromSlice(collPerSlice));
            } catch (arangodb::basics::Exception const& e) {
              LOG_TOPIC("181fa", DEBUG, Logger::AUTHENTICATION) << e.message();
            }
          }
        }
      }
    } else {
      LOG_TOPIC("c4dd7", DEBUG, arangodb::Logger::CONFIG)
          << "updating deprecated access rights struct for user '"
          << userSlice.stringView() << "'";
      VPackValueLength length;
      char const* value = obj.value.getString(length);

      if (TRI_CaseEqualString(value, "rw", 2)) {
        entry.grantDatabase(dbName, auth::Level::RW);
        entry.grantCollection(dbName, "*", auth::Level::RW);
      } else if (TRI_CaseEqualString(value, "ro", 2)) {
        entry.grantDatabase(dbName, auth::Level::RO);
        entry.grantCollection(dbName, "*", auth::Level::RO);
      }
    }
  }
}

auth::User auth::User::fromDocument(VPackSlice const& slice) {
  if (slice.isNone() || !slice.isObject()) {
    THROW_ARANGO_EXCEPTION(TRI_ERROR_BAD_PARAMETER);
  }

  VPackSlice const keySlice =
      transaction::helpers::extractKeyFromDocument(slice);
  if (!keySlice.isString()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "cannot extract _key");
  }

  RevisionId rev = transaction::helpers::extractRevFromDocument(slice);
  if (rev.empty()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "cannot extract _rev");
  }

  // extract "user" attribute
  VPackSlice const userSlice = slice.get("user");
  if (!userSlice.isString()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "cannot extract username");
  }

  VPackSlice const authDataSlice = slice.get("authData");

  if (!authDataSlice.isObject()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "cannot extract authData");
  }

  VPackSlice const simpleSlice = authDataSlice.get("simple");

  if (!simpleSlice.isObject()) {
    LOG_TOPIC("e159f", DEBUG, arangodb::Logger::AUTHENTICATION)
        << "cannot extract simple";
    return {"", RevisionId::none()};
  }

  VPackSlice const methodSlice = simpleSlice.get("method");
  VPackSlice const saltSlice = simpleSlice.get("salt");
  VPackSlice const hashSlice = simpleSlice.get("hash");

  if (!methodSlice.isString() || !saltSlice.isString() ||
      !hashSlice.isString()) {
    LOG_TOPIC("09122", DEBUG, arangodb::Logger::AUTHENTICATION)
        << "cannot extract password internals";
    return {"", RevisionId::none()};
  }

  // extract "active" attribute
  VPackSlice const activeSlice = authDataSlice.get("active");

  if (!activeSlice.isBoolean()) {
    LOG_TOPIC("857e0", DEBUG, arangodb::Logger::AUTHENTICATION)
        << "cannot extract active flag";
    return {"", RevisionId::none()};
  }

  auth::User entry(keySlice.copyString(), rev);
  entry._active = activeSlice.getBool();
  entry._username = userSlice.copyString();
  entry._passwordMethod = methodSlice.copyString();
  entry._passwordSalt = saltSlice.copyString();
  entry._passwordHash = hashSlice.copyString();

  // extract "databases" attribute
  VPackSlice const databasesSlice = slice.get("databases");

  if (databasesSlice.isObject()) {
    fromDocumentDatabases(entry, databasesSlice, userSlice);
  }

  VPackSlice userDataSlice = slice.get("userData");
  if (userDataSlice.isObject() && !userDataSlice.isEmptyObject()) {
    entry._userData.clear();
    entry._userData.add(userDataSlice);
  }

  VPackSlice userConfigSlice = slice.get("configData");
  if (userConfigSlice.isObject() && !userConfigSlice.isEmptyObject()) {
    entry._configData.clear();
    entry._configData.add(userConfigSlice);
  }

  VPackSlice userAccessTokens = slice.get("accessTokens");
  if (userAccessTokens.isArray()) {
    entry._accessTokens.clear();
    entry._accessTokens.add(userAccessTokens);
  } else {
    VPackArrayBuilder a(&entry._accessTokens);
  }

  // ensure the root user always has the right to change permissions
  if (entry._username == "root") {
    entry.grantDatabase(StaticStrings::SystemDatabase, auth::Level::RW);
    entry.grantCollection(StaticStrings::SystemDatabase, "*", auth::Level::RW);
  }

  // build authentication entry
  return entry;
}

// ===================== Constructor =======================

auth::User::User(std::string&& key, RevisionId rid)
    : _key(std::move(key)), _rev(rid), _loaded(TRI_microtime()) {}

// ======================= Methods ==========================

void auth::User::touch() { _loaded = TRI_microtime(); }

bool auth::User::checkAccessToken(std::string const& token,
                                  std::optional<double>& validUntil) const {
  auto now = TRI_microtime();

  for (auto const& doc : VPackArrayIterator(_accessTokens.slice())) {
    VPackSlice a = doc.get("active");

    if (!a.isBool() || !a.getBoolean()) {
      continue;
    }

    VPackSlice e = doc.get("valid_until");

    if (!e.isNumber() || e.getNumericValue<double>() < now) {
      continue;
    }

    VPackSlice n = doc.get("token");

    if (n.isString()) {
      size_t len;
      char const* nValue = n.getString(len);

      if (len == token.size() && std::string(nValue, len) == token) {
        validUntil = e.getNumericValue<double>();
        return true;
      }
    }
  }

  return false;
}

bool auth::User::checkPassword(std::string const& password) const {
  std::string hash;
  auto res = HexHashFromData(_passwordMethod, _passwordSalt + password, hash);
  if (res != TRI_ERROR_NO_ERROR) {
    THROW_ARANGO_EXCEPTION_MESSAGE(res,
                                   "Could not calculate hex-hash from input");
  }
  return _passwordHash == hash;
}

void auth::User::updatePassword(std::string const& password) {
  std::string hash;
  auto res = HexHashFromData(_passwordMethod, _passwordSalt + password, hash);
  if (res != TRI_ERROR_NO_ERROR) {
    THROW_ARANGO_EXCEPTION_MESSAGE(res,
                                   "Could not calculate hex-hash from input");
  }
  _passwordHash = hash;
}

VPackBuilder auth::User::toVPackBuilder() const {
  TRI_ASSERT(!_username.empty());

  VPackBuilder builder;
  {
    VPackObjectBuilder o(&builder, true);

    if (!_key.empty()) {
      builder.add(StaticStrings::KeyString, VPackValue(_key));
    }
    if (_rev.isSet()) {
      builder.add(StaticStrings::RevString, VPackValue(_rev.toString()));
    }

    builder.add("user", VPackValue(_username));

    // authData sub-object
    {
      VPackObjectBuilder o2(&builder, "authData", true);
      builder.add("active", VPackValue(_active));
      {
        VPackObjectBuilder o3(&builder, "simple", true);
        builder.add("hash", VPackValue(_passwordHash));
        builder.add("salt", VPackValue(_passwordSalt));
        builder.add("method", VPackValue(_passwordMethod));
      }
    }
    {
      // databases sub-object
      VPackObjectBuilder o2(&builder, "databases", true);
      for (auto const& dbCtxPair : _dbAccess) {
        VPackObjectBuilder o3(&builder, dbCtxPair.first, true);

        // permissions
        {
          VPackObjectBuilder o4(&builder, "permissions", true);
          auth::Level lvl = dbCtxPair.second._databaseAuthLevel;
          AddAuthLevel(builder, lvl);
        }

        // collections
        {
          VPackObjectBuilder o5(&builder, "collections", true);

          for (auto const& colAccessPair : dbCtxPair.second._collectionAccess) {
            VPackObjectBuilder o6(&builder, colAccessPair.first, true);
            VPackObjectBuilder o7(&builder, "permissions", true);
            AddAuthLevel(builder, colAccessPair.second);
          }
        }
      }
    }

    if (!_userData.isEmpty() && _userData.isClosed() &&
        _userData.slice().isObject()) {
      builder.add("userData", _userData.slice());
    }

    if (!_configData.isEmpty() && _configData.isClosed() &&
        _configData.slice().isObject()) {
      builder.add("configData", _configData.slice());
    }

    if (!_accessTokens.isEmpty() && _accessTokens.isClosed() &&
        _accessTokens.slice().isArray()) {
      builder.add("accessTokens", _accessTokens.slice());
    }
  }
  return builder;
}

namespace {

bool isEmptyData(VPackSlice data) {
  return data.isNone() || (data.isObject() && data.isEmptyObject());
}

// for userData even a change between a missing value, null and an empty
// object must show up in the audit trail
bool identicalData(VPackSlice lhs, VPackSlice rhs) {
  if (lhs.isNone() || rhs.isNone()) {
    return lhs.isNone() && rhs.isNone();
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
}

// for configData, the web UI's settings, a missing value and an empty object
// are no change worth reporting
bool sameData(VPackSlice lhs, VPackSlice rhs) {
  if (isEmptyData(lhs) || isEmptyData(rhs)) {
    return isEmptyData(lhs) && isEmptyData(rhs);
  }
  return basics::VelocyPackHelper::equal(lhs, rhs, false);
}

}  // namespace

std::string auth::User::describe() const {
  std::vector<std::string_view> items;
  items.emplace_back(_active ? "active=true" : "active=false");
  if (!userData().isNone()) {
    items.emplace_back("userData set");
  }
  return absl::StrJoin(items, ", ");
}

std::optional<std::string> auth::User::describeChangeTo(
    User const& after) const {
  std::vector<std::string_view> items;
  if (_passwordHash != after._passwordHash ||
      _passwordSalt != after._passwordSalt ||
      _passwordMethod != after._passwordMethod) {
    items.emplace_back("password changed");
  }
  if (_active != after._active) {
    items.emplace_back(after._active ? "active: false -> true"
                                     : "active: true -> false");
  }
  if (!identicalData(userData(), after.userData())) {
    items.emplace_back("userData changed");
  }
  if (!sameData(configData(), after.configData())) {
    items.emplace_back("configData changed");
  }
  if (items.empty()) {
    return std::nullopt;
  }
  return absl::StrJoin(items, ", ");
}

Result auth::User::createAccessToken(std::string const& name, double validUntil,
                                     VPackBuilder& builder) {
  if (name.empty()) {
    return {TRI_ERROR_BAD_PARAMETER, "'name' must not be empty"};
  }

  double now = TRI_microtime();
  bool active = true;

  if (validUntil < now) {
    active = false;
  }

  auto rand = SslInterface::sslRandBytes(32);
  if (!rand.has_value()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_INTERNAL,
                                   "Could not generate random data");
  }

  VPackBuilder jwt;
  {
    VPackObjectBuilder o(&jwt, true);
    o->add("e", uint64_t(validUntil));
    o->add("c", uint64_t(now));
    o->add("u", _username);
    o->add("r", StringUtils::encodeHex(rand.value()));
  }

  StringBuffer buffer;
  buffer.appendText(jwt.toJson());

  // do not compress as this will make the text larger
  // buffer.gzipCompress(false);

  std::string token = "v1." + StringUtils::encodeHex(buffer.toString());
  std::string fingerprint =
      token.size() > 6
          ? token.substr(0, 3) + ".." + token.substr(token.size() - 6)
          : "error";

  uint64_t id = 0;
  VPackBuilder newTokens;

  {
    VPackArrayBuilder ap(&newTokens);

    if (!_accessTokens.isEmpty() && _accessTokens.slice().isArray()) {
      for (auto const& doc : VPackArrayIterator(_accessTokens.slice())) {
        VPackSlice n = doc.get("name");

        if (n.isString()) {
          size_t len;
          char const* nameValue = n.getString(len);
          if (len > 0 && name == std::string(nameValue, len)) {
            return {TRI_ERROR_ARANGO_DUPLICATE_NAME};
          }
        }

        VPackSlice v = doc.get("id");

        uint64_t m = v.getNumericValue<uint64_t>();

        if (id < m) {
          id = m;
        }

        ap->add(doc);
      }
    }

    ++id;

    builder.clear();
    {
      VPackObjectBuilder o(&builder, true);
      o->add("id", id);
      o->add("name", name);
      o->add("valid_until", uint64_t(validUntil));
      o->add("created_at", uint64_t(now));
      o->add("fingerprint", fingerprint);
      o->add("active", active);
      o->add("token", token);
    }
    newTokens.add(builder.slice());
  }

  _accessTokens = newTokens;

  return TRI_ERROR_NO_ERROR;
}

Result auth::User::getAccessTokens(VPackBuilder& builder) const {
  double now = TRI_microtime();

  VPackBuilder tokens;
  {
    VPackArrayBuilder a(&tokens);

    for (auto const& doc : VPackArrayIterator(_accessTokens.slice())) {
      VPackSlice v = doc.get("valid_until");
      uint64_t validUntil = v.getNumericValue<uint64_t>();

      VPackSlice w = doc.get("active");
      bool active = w.getBoolean();

      if (active && validUntil < now) {
        active = false;
      }

      VPackObjectBuilder b(&tokens, true);
      b->add("id", doc.get("id"));
      b->add("name", doc.get("name"));
      b->add("valid_until", validUntil);
      b->add("created_at", doc.get("created_at"));
      b->add("fingerprint", doc.get("fingerprint"));
      b->add("active", active);
    }
  }

  builder.clear();
  VPackObjectBuilder o(&builder, true);
  o->add("tokens", tokens.slice());

  return TRI_ERROR_NO_ERROR;
}

Result auth::User::deleteAccessToken(uint64_t id) {
  VPackBuilder newTokens;

  {
    VPackArrayBuilder ap(&newTokens);

    if (!_accessTokens.isEmpty() && _accessTokens.slice().isArray()) {
      for (auto const& doc : VPackArrayIterator(_accessTokens.slice())) {
        VPackSlice v = doc.get("id");
        uint64_t m = v.getNumericValue<uint64_t>();

        if (m != id) {
          newTokens.add(doc);
        }
      }
    }
  }

  _accessTokens = newTokens;

  return TRI_ERROR_NO_ERROR;
}

void auth::User::grantDatabase(std::string const& dbname, auth::Level level) {
  if (dbname.empty() || level == auth::Level::UNDEFINED) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "Cannot set rights for empty db name");
  }
  if (_username == "root" && dbname == StaticStrings::SystemDatabase &&
      level != auth::Level::RW) {
    THROW_ARANGO_EXCEPTION_MESSAGE(
        TRI_ERROR_FORBIDDEN, "Cannot lower access level of 'root' to _system");
  }
  LOG_TOPIC("b9d75", DEBUG, Logger::AUTHENTICATION)
      << _username << ": Granting " << auth::convertFromAuthLevel(level)
      << " on " << dbname;

  auto it = _dbAccess.find(dbname);
  if (it != _dbAccess.end()) {
    it->second._databaseAuthLevel = level;
  } else {
    // grantDatabase is not supposed to change any rights on the
    // collection level code which relies on the old behavior
    // will need to be adjusted
    _dbAccess.try_emplace(dbname, DBAuthContext(level, CollLevelMap()));
  }
}

/// Removes the entry, returns true if entry existed
bool auth::User::removeDatabase(std::string const& dbname) {
  if (dbname.empty()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "Cannot remove rights for empty db name");
  }
  if (_username == "root" && dbname == StaticStrings::SystemDatabase) {
    THROW_ARANGO_EXCEPTION_MESSAGE(
        TRI_ERROR_FORBIDDEN, "Cannot remove access level of 'root' to _system");
  }
  LOG_TOPIC("f1382", DEBUG, Logger::AUTHENTICATION)
      << _username << ": Removing grant on " << dbname;
  return _dbAccess.erase(dbname) > 0;
}

void auth::User::grantCollection(std::string const& dbname,
                                 std::string const& cname,
                                 auth::Level const level) {
  if (dbname.empty() || cname.empty() || level == auth::Level::UNDEFINED) {
    THROW_ARANGO_EXCEPTION_MESSAGE(
        TRI_ERROR_BAD_PARAMETER,
        "Cannot set rights for empty db / collection name");
  } else if (cname[0] == '_') {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "Cannot set rights for system collections");
  } else if (_username == "root" && dbname == StaticStrings::SystemDatabase &&
             cname == "*" && level != auth::Level::RW) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_FORBIDDEN,
                                   "Cannot lower access level of 'root' to "
                                   " a system collection");
  } else if (dbname == "*" && cname != "*") {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_BAD_PARAMETER,
                                   "Invalid database / collection pair");
  }
  LOG_TOPIC("d333a", DEBUG, Logger::AUTHENTICATION)
      << _username << ": Granting " << auth::convertFromAuthLevel(level)
      << " on " << dbname << "/" << cname;

  auto [it, emplaced] = _dbAccess.try_emplace(
      dbname, arangodb::lazyConstruct([&] {
        // do not overwrite wildcard access to a database, by granting more
        // specific rights to a collection in a specific db
        auth::Level lvl = auth::Level::UNDEFINED;
        return DBAuthContext(lvl, CollLevelMap({{cname, level}}));
      }));
  if (!emplaced) {
    it->second._collectionAccess[cname] = level;
  }
}

/// Removes the collection right, returns true if entry existed
bool auth::User::removeCollection(std::string const& dbname,
                                  std::string const& cname) {
  if (dbname.empty() || cname.empty()) {
    THROW_ARANGO_EXCEPTION_MESSAGE(
        TRI_ERROR_BAD_PARAMETER,
        "Cannot set rights for empty db / collection name");
  }
  if (_username == "root" && dbname == StaticStrings::SystemDatabase &&
      (cname == "*")) {
    THROW_ARANGO_EXCEPTION_MESSAGE(TRI_ERROR_FORBIDDEN,
                                   "Cannot lower access level of 'root' to "
                                   " a collection in _system");
  }
  LOG_TOPIC("78e62", DEBUG, Logger::AUTHENTICATION)
      << _username << ": Removing grant on " << dbname << "/" << cname;
  auto const& it = _dbAccess.find(dbname);
  if (it != _dbAccess.end()) {
    return it->second._collectionAccess.erase(cname) > 0;
  }
  return false;
}

// Resolve the access level for this database.
auth::Level auth::User::configuredDBAuthLevel(std::string_view dbname) const {
  auto it = _dbAccess.find(dbname);
  if (it != _dbAccess.end()) {
    // found specific grant
    return it->second._databaseAuthLevel;
  }
  return auth::Level::UNDEFINED;
}

// Resolve rights for the specified collection.
auth::Level auth::User::configuredCollectionAuthLevel(
    std::string const& dbname, std::string const& cname) const {
  auto it = _dbAccess.find(dbname);
  if (it != _dbAccess.end()) {
    // Second try to find a specific grant
    auto pair = it->second._collectionAccess.find(cname);
    if (pair != it->second._collectionAccess.end()) {
      return pair->second;  // found specific collection grant
    }
  }
  return auth::Level::UNDEFINED;
}

auth::Level auth::User::databaseAuthLevel(std::string_view dbname) const {
  // Will not return Level::UNDEFINED!
  auth::Level lvl = configuredDBAuthLevel(dbname);
  if (lvl == auth::Level::UNDEFINED && dbname != "*") {
    // take best from wildcard or _system
    auto it = _dbAccess.find("*");
    if (it != _dbAccess.end()) {
      lvl = std::max(it->second._databaseAuthLevel, lvl);
    }
    if (dbname != StaticStrings::SystemDatabase) {
      it = _dbAccess.find(StaticStrings::SystemDatabase);
      if (it != _dbAccess.end()) {
        lvl = std::max(it->second._databaseAuthLevel, lvl);
      }
    }
  }

  return std::max(lvl, auth::Level::NONE);
}

/// Find the access level for a collection. Will automatically try to fall back
/// Must not return Level::UNDEFINED!
auth::Level auth::User::collectionAuthLevel(std::string_view dbname,
                                            std::string_view cname) const {
  if (cname.empty() || (dbname == "*" && cname != "*")) {
    return auth::Level::NONE;  // invalid collection names
  }
  // we must have got a non-empty collection name when we get here
  TRI_ASSERT(cname[0] < '0' || cname[0] > '9');

  bool isSystem = cname[0] == '_';
  if (isSystem) {
    // disallow access to _system/_users for everyone
    if (dbname == StaticStrings::SystemDatabase &&
        cname == StaticStrings::UsersCollection) {
      return auth::Level::NONE;
    }
    return databaseAuthLevel(dbname);
  }

  auth::Level lvl = auth::Level::NONE;
  if (dbname != "*") {
    // skip special rules for wildcard
    auto it =
        _dbAccess.find(std::string(dbname));  // FIXME: std::string-Wicklung
    if (it != _dbAccess.end()) {
      // Second try to find a specific grant
      auto pair = it->second._collectionAccess.find(cname);
      if (pair != it->second._collectionAccess.end()) {
        return std::max(pair->second, lvl);  // found specific collection grant
      } else if (cname == "*") {
        // skip special rules for wildcard
        return auth::Level::NONE;
      }

      // Fallback step 1.
      lvl = std::max(it->second._databaseAuthLevel, lvl);
      pair = it->second._collectionAccess.find("*");
      if (pair != it->second._collectionAccess.end()) {
        // found wildcard collection grant, take better default
        lvl = std::max(pair->second, lvl);
      }
    }

    if (dbname != StaticStrings::SystemDatabase) {
      // Fallback step 3. look into _system
      it = _dbAccess.find(StaticStrings::SystemDatabase);
      if (it != _dbAccess.end()) {
        lvl = std::max(it->second._databaseAuthLevel, lvl);
      }
    }
  }

  // Fallback step 2. is to look into the "*" database
  auto it = _dbAccess.find("*");
  if (it != _dbAccess.end()) {
    lvl = std::max(it->second._databaseAuthLevel, lvl);
    // this is always a non-system collection
    auto pair = it->second._collectionAccess.find("*");
    if (pair != it->second._collectionAccess.end()) {
      // found wildcard collection grant, take better default
      lvl = std::max(pair->second, lvl);
    }
  }

  return lvl;
}
