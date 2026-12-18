'use strict';
const router = require('@arangodb/foxx/router')();
module.context.use(router);
router.get('/config', (req, res) => {
  res.json(module.context.configuration);
});
