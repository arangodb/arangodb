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

#include <optional>
#include <set>
#include <string>

#include "Auth/Common.h"
#include "Basics/MemoryTypes/MemoryTypes.h"
#include "Basics/TransparentStringHash.h"
#include "VocBase/Identifiers/RevisionId.h"

#include <velocypack/Builder.h>
#include <velocypack/Slice.h>

namespace arangodb::auth {

// This class represents a 'user' entry.  It contains structures to
// store the access levels for databases and collections.  The user
// object must be serialized via `toVPackBuilder()` and written to the
// `_users` collection after modifying it.

class User {
  friend class UserManagerImpl;

 public:
  static User newUser(std::string const& user, std::string const& pass);
  static User fromDocument(velocypack::Slice const&);

 private:
  static void fromDocumentDatabases(auth::User&,
                                    velocypack::Slice const& databases,
                                    velocypack::Slice const& user);

 public:
  std::string const& key() const { return _key; }
  RevisionId rev() const { return _rev; }
  // updates the user's `_loaded` attribute
  void touch();

  std::string const& username() const { return _username; }
  std::string const& passwordMethod() const { return _passwordMethod; }
  std::string const& passwordSalt() const { return _passwordSalt; }
  std::string const& passwordHash() const { return _passwordHash; }
  bool isActive() const { return _active; }

  bool checkPassword(std::string const& password) const;
  void updatePassword(std::string const& password);
  // Checks whether `token` is one of this user's active, non-expired
  // personal access tokens. `validUntil` is only ever written to on
  // success, where it is set to the token's own expiration timestamp
  // (seconds since epoch); on failure (return value false) it is left
  // unmodified. Initialize it to `std::nullopt` before the call if you
  // need to tell whether it was set.
  bool checkAccessToken(std::string const& token,
                        std::optional<double>& validUntil) const;

  velocypack::Builder toVPackBuilder() const;

  // Human-readable descriptions for the security log (account management).
  // They never contain secrets such as passwords, password hashes or salts.
  // Database and collection permissions and access tokens are left out: they
  // are switched off under RBAC, which FedRAMP deployments always use.

  // Describes the attributes of a newly created user.
  std::string describe() const;

  // Describes what differs in `after`, a later state of the same user, or
  // nullopt if no relevant attribute differs.
  std::optional<std::string> describeChangeTo(User const& after) const;

  void setActive(bool active) { _active = active; }

  // Grant specific access rights for db. The default "*" is also a
  // valid database name
  void grantDatabase(std::string const& dbname, auth::Level level);

  // Removes the entry, returns true if entry existed
  bool removeDatabase(std::string const& dbname);

  // Grant collection rights, "*" is a valid parameter for dbname and
  // collection.  The combination of "*"/"*" is automatically used for
  // the root
  void grantCollection(std::string const& dbname, std::string const& cname,
                       auth::Level level);

  // Removes the collection right, returns true if entry existed
  bool removeCollection(std::string const& dbname,
                        std::string const& collection);

  // Resolve the access level for this database.
  auth::Level configuredDBAuthLevel(std::string_view dbname) const;
  // Resolve rights for the specified collection.
  auth::Level configuredCollectionAuthLevel(std::string const& dbname,
                                            std::string const& cname) const;

  // Resolve the access level for this database. Might fall back to
  // the special '*' entry if the specific database is not found
  auth::Level databaseAuthLevel(std::string_view dbname) const;

  // Resolve rights for the specified collection. Falls back to the
  // special '*' entry if either the database or collection is not
  // found.
  auth::Level collectionAuthLevel(std::string_view dbname,
                                  std::string_view cname) const;

  // Content of `userData` fields
  velocypack::Slice userData() const { return _userData.slice(); }

  // Set content of `userData` fields
  void setUserData(velocypack::Builder&& b) { _userData = std::move(b); }

  // Content of internal `configData` field, used by the WebUI
  velocypack::Slice configData() const { return _configData.slice(); }

  // Set content of internal `configData` field, used by the WebUI
  void setConfigData(velocypack::Builder&& b) { _configData = std::move(b); }

  // Get all access tokens
  Result getAccessTokens(velocypack::Builder& builder) const;

  // Create an access token
  Result createAccessToken(std::string const& name, double validUntil,
                           velocypack::Builder& b);

  // Delete an access token
  Result deleteAccessToken(uint64_t id);

  // Time in seconds (since epoch) when user was loaded
  double loaded() const { return _loaded; }

#ifdef USE_ENTERPRISE
  std::set<std::string> const& roles() const { return _roles; }
  void setRoles(std::set<std::string> const& roles) { _roles = roles; }
#endif

 private:
  User(std::string&& key, RevisionId rid);

  typedef std::unordered_map<std::string, auth::Level,
                             arangodb::hash_monitored_string, std::equal_to<>>
      CollLevelMap;

  struct DBAuthContext {
    DBAuthContext(auth::Level dbLvl, CollLevelMap const& coll)
        : _databaseAuthLevel(dbLvl), _collectionAccess(coll) {}

    DBAuthContext(auth::Level dbLvl, CollLevelMap&& coll)
        : _databaseAuthLevel(dbLvl), _collectionAccess(std::move(coll)) {}

   public:
    auth::Level _databaseAuthLevel;
    CollLevelMap _collectionAccess;
  };

 private:
  // a member which describes the account must also be compared in
  // describeChangeTo, or its changes are missing from the security log
  std::string _key;
  RevisionId _rev;
  bool _active = true;

  std::string _username;
  std::string _passwordMethod;
  std::string _passwordSalt;
  std::string _passwordHash;
  std::unordered_map<std::string, DBAuthContext, basics::TransparentStringHash,
                     std::equal_to<>>
      _dbAccess;

  velocypack::Builder _userData;
  velocypack::Builder _configData;
  velocypack::Builder _accessTokens;

  // Time when user was loaded from DB
  double _loaded;

#ifdef USE_ENTERPRISE
  // @brief roles this user has
  std::set<std::string> _roles;
#endif
};
}  // namespace arangodb::auth
