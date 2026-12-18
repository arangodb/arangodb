/* jshint globalstrict:true, strict:true, maxlen: 5000 */
/* global describe, before, after, it */

// //////////////////////////////////////////////////////////////////////////////
// / DISCLAIMER
// /
// / Copyright 2014-2026 ArangoDB GmbH, Cologne, Germany
// / Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
// /
// / Licensed under the Business Source License 1.1 (the "License");
// / you may not use this file except in compliance with the License.
// / You may obtain a copy of the License at
// /
// /     https://github.com/arangodb/arangodb/blob/devel/LICENSE
// /
// / Unless required by applicable law or agreed to in writing, software
// / distributed under the License is distributed on an "AS IS" BASIS,
// / WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// / See the License for the specific language governing permissions and
// / limitations under the License.
// /
// / Copyright holder is ArangoDB GmbH, Cologne, Germany
// /
// //////////////////////////////////////////////////////////////////////////////

'use strict';

const expect = require('chai').expect;
const users = require('@arangodb/users');
const helper = require('@arangodb/testutils/user-helper');
const foxxManager = require('@arangodb/foxx/manager');
const dbName = helper.dbName;
const rightLevels = helper.rightLevels;
const errors = require('@arangodb').errors;
const fs = require('fs');
const basePath = fs.makeAbsolute(fs.join(require('internal').pathForTesting('common'), 'test-data', 'apps'));

const userSet = helper.userSet;
const systemLevel = helper.systemLevel;
const dbLevel = helper.dbLevel;
const colLevel = helper.colLevel;

const arangodb = require('@arangodb');
const arango = require('@arangodb').arango;
let connectionHandle = arango.getConnectionHandle();
const aql = arangodb.aql;
const db = require('internal').db;
for (let l of rightLevels) {
  systemLevel[l] = new Set();
  dbLevel[l] = new Set();
  colLevel[l] = new Set();
}

helper.switchUser('root', '_system');
helper.removeAllUsers();
helper.generateAllUsers();

describe('User Rights Management', () => {
  it('should check if all users are created', () => {
    helper.switchUser('root', '_system');
    expect(userSet.size).to.be.greaterThan(0);
    expect(userSet.size).to.equal(helper.userCount);
    for (let name of userSet) {
      expect(users.document(name), `Could not find user: ${name}`).to.not.be.undefined;
    }
  });

  it('should test rights for', () => {
    expect(userSet.size).to.be.greaterThan(0);
    for (let name of userSet) {
      let canUse = false;
      try {
        helper.switchUser(name, dbName);
        canUse = true;
      } catch (e) {
        canUse = false;
      }

      if (canUse) {
        describe(`user ${name}`, () => {
          const mount = `/${name}_mount`;
          before(() => {
            helper.switchUser(name, dbName);
            db._useDatabase(dbName);
          });

          after(() => {
            helper.switchUser('root', dbName);
            try {
              foxxManager.uninstall(mount, {force: true});
            } catch (e) {}
          });

          it('register a Foxx service', () => {
            if (dbLevel['rw'].has(name)) {
              try {
                foxxManager.install(fs.join(basePath, 'minimal-working-service'), mount);
                const size = db._query(aql`
                  FOR service IN _apps
                  FILTER service.mount == ${mount}
                  RETURN service.checksum
                `).toArray().length;
                expect(size).to.equal(1, `${name} could not register foxx service with sufficient rights`);
                // The service should return the user we acces it as:
                let res = arango.PUT(mount, '');
                expect(res.hello._documents[0]).to.be.equal(name);
              } catch (e) {
                if (e.errorNum === errors.ERROR_ARANGO_READ_ONLY.code ||
                    e.errorNum === errors.ERROR_FORBIDDEN.code) {
                  expect(false).to.be.equal(true, `${name} could not register Foxx service with sufficient rights`);
                } // FIXME: workaround ignore all other errors for now
              }
            } else {
              try {
                foxxManager.install(fs.join(basePath, 'minimal-working-service'), mount);
              } catch (e) {
                // expect(e.errorNum).to.equal(errors.ERROR_ARANGO_READ_ONLY.code);
                // TODO should be forbidden rather than read only
                // expect(e.errorNum).to.equal(errors.ERROR_FORBIDDEN.code);
              }
              helper.switchUser('root', dbName);
              const size = db._query(aql`
                FOR service IN _apps
                FILTER service.mount == ${mount}
                RETURN service.checksum
              `).toArray().length;
              helper.switchUser(name, dbName);
              expect(size).to.equal(0, `${name} could register Foxx service with insufficient rights`);
            }
          });
        });
      }
    }
  });
});

describe('Foxx service storage access', () => {
  const mount = '/password_config_mount';
  const qs = `mount=${encodeURIComponent(mount)}`;
  const secret = 'stored-secret';
  const connectableUsers = () => [...dbLevel['rw'], ...dbLevel['ro']];
  const canWrite = (name) => dbLevel['rw'].has(name);

  before(() => {
    helper.switchUser('root', dbName);
    foxxManager.install(fs.join(basePath, 'with-password-configuration'), mount);
    const res = arango.PUT(`/_api/foxx/configuration?${qs}`,
                           {secret, label: 'visible'});
    expect(res.error).to.not.equal(true, JSON.stringify(res));
  });

  after(() => {
    helper.switchUser('root', dbName);
    try {
      foxxManager.uninstall(mount, {force: true});
    } catch (e) {}
  });

  it('only users with database write access can read _apps and _appbundles', () => {
    for (const name of connectableUsers()) {
      helper.switchUser(name, dbName);
      for (const collection of ['_apps', '_appbundles']) {
        let errorNum = null;
        try {
          db._query(`FOR doc IN ${collection} RETURN doc`).toArray();
        } catch (e) {
          errorNum = e.errorNum;
        }
        const expected = canWrite(name) ? null : errors.ERROR_FORBIDDEN.code;
        expect(errorNum).to.equal(expected, `${name} reading ${collection}`);
      }
    }
  });

  it('password configuration values are only returned to users with database write access', () => {
    for (const name of connectableUsers()) {
      helper.switchUser(name, dbName);
      const expected = canWrite(name) ? secret : undefined;
      const full = arango.GET(`/_api/foxx/configuration?${qs}`);
      expect(full.secret.current).to.equal(expected, `${name} full configuration`);
      expect(full.secret.currentRaw).to.equal(expected, `${name} raw configuration`);
      expect(full.label.current).to.equal('visible', `${name} full configuration`);
      const minimal = arango.GET(`/_api/foxx/configuration?${qs}&minimal=true`);
      expect(minimal.secret).to.equal(expected, `${name} minimal configuration`);
      expect(minimal.label).to.equal('visible', `${name} minimal configuration`);
      const ui = arango.GET(`/_admin/aardvark/foxxes/config?${qs}`);
      expect(ui.secret.current).to.equal(expected, `${name} web UI configuration`);
      expect(ui.label.current).to.equal('visible', `${name} web UI configuration`);
    }
  });

  it('only users with database write access can download the service bundle', () => {
    for (const name of connectableUsers()) {
      helper.switchUser(name, dbName);
      const res = arango.POST_RAW(`/_api/foxx/download?${qs}`, '');
      expect(res.code).to.equal(canWrite(name) ? 200 : 403, `${name} download`);
    }
  });

  it('a refused configuration change does not alter the running service', () => {
    for (const name of dbLevel['ro']) {
      helper.switchUser(name, dbName);
      for (let i = 0; i < 5; ++i) {
        const res = arango.PATCH(`/_api/foxx/configuration?${qs}`,
                                 {secret: 'attacker-secret'});
        expect(res.error).to.equal(true, `${name} could change configuration`);
      }
      for (let i = 0; i < 20; ++i) {
        const res = arango.GET(`${mount}/config`);
        expect(res.secret).to.equal(secret, `${name} altered the running service`);
      }
    }
  });
});
after(() => {
  arango.connectHandle(connectionHandle);
  db._drop('UnitTestCollection');
  db._useDatabase('_system');
});
