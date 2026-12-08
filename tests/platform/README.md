# Platform tests

Tests that run inside an ArangoDB platform: a Kubernetes deployment managed by
the kube-arangodb operator, with the gateway and RBAC enforced by the central
authorization service and by every arangod through the authorization sidecar
in its pod.

```
tests/platform/
  charts/arangodb-core-tests/   Helm chart with the tests
    files/*.js                  test scripts, run by arangosh
    templates/tests/            one `helm test` pod per test, and the
                                wait-for-token pod that runs before them
  package-chart.sh              packages the chart for one build
```

## How it runs

Nothing in this repository starts a platform. `framework-helper jenkins ci`
(from arangodb-platform-framework) triggers the Jenkins job
`OperatorTestInvokePlatformCI`, which creates an ArangoDeployment in the
devstack EKS cluster, installs charts from the dev chart registry as platform
services and runs `helm test` for them. The tests are therefore shipped as a
chart:

* The test pods run the `arangodb/client-tools-test` image of the commit under
  test. The scripts come from a ConfigMap in the chart, so no separate test
  image is built.
* The ArangoDeployment runs the `arangodb/core-test` image of the same commit.
* The chart contains an `ArangoPermissionToken` with an allow-all policy. The
  operator mounts its JWT into the test pods (`ARANGO_TOKEN`), which use it for
  administrative requests. The pods get the deployment's address from
  `ARANGO_DEPLOYMENT_ENDPOINT`, which is the gateway.
* `helm test` may start before the platform is ready for the tests; the job
  only sleeps for a fixed time before it. The chart therefore waits itself,
  in two places. The `wait-for-token` pod (hook weight -10, so Helm runs it
  to completion first) polls the Kubernetes API until the token is `Ready`.
  That cannot be done in a test pod: the operator's admission webhook refuses
  to create a pod that refers to a token which is not `Ready`. The pod's
  service account may read that one token and nothing else. Each test script
  then waits until arangod accepts the token and the management API knows
  the role, before it changes anything.
* The predefined roles (`managed:predefined:coredb-developer`, ...) get their
  policies from the `arangodb-core-rbac-permissions` chart, which is installed
  as a second service.

### In CircleCI

Set the pipeline parameter `run-platform-tests` to `true`. This adds the
`test-docker-images` workflow (as `create-test-docker-images=ubuntu` does) with
two more jobs after `push-test-manifest`:

| Job | Does |
|---|---|
| `publish-platform-test-chart` | packages the chart as version `0.0.0-g<community sha7>-g<enterprise sha7>`, uploads it to `s3://arangodb-platform-dev-chart-registry/charts/coredb/arangodb-core-tests/` and regenerates the registry's `index.yaml` |
| `platform-tests` | `framework-helper jenkins ci` with the features `rbac`, `rbac_enforced` and `rbac_coredb`, the `core-test` image under its tag `<community sha7>_<enterprise sha7>-enterprise`, both charts as services and `--test arangodb-core-tests`; stores the Jenkins artifacts (`junit.xml`, debug packages) |

The `-enterprise` tag is a temporary workaround. It is a second tag of the
same manifest, which `push-test-manifest` pushes only in this case. The
Platform IT test runner runs its case only if the server image reference
contains "enterprise"
([`FilterEnterprise`](https://github.com/arangodb/kube-arangodb-test/blob/23ba3fc66daa84fa9c024d82da4450c49d1b2777/pkg/testing/fixtures/filter_enterprise.go#L18-L27)
in kube-arangodb-test), and reports `Found 0 test case(s) to run` otherwise.
According to the runner's maintainer the edition should be discovered from
`/_api/version` instead of the image name; the tag can be dropped once that
is the case.

Both jobs run in the framework runner image on the self-hosted
`arangodb/small-amd64` runner class. They depend on the following, none of
which is defined in this repository:

* context `aws` and an IAM role (pipeline parameter `platform-chart-role`,
  default `circleci-project-dev-coredb`) that may write below
  `charts/coredb/arangodb-core-tests/` in the dev chart registry bucket and
  start the `arangodb-platform-dev-lambda-s3` state machine,
* context `ArangoML-CI-Jenkins` with a Jenkins account (`MY_CI_USERNAME`,
  `MY_CI_PASSWORD`) that may build `OperatorTestInvokePlatformCI`.

## Tests

### rbac-smoke

`charts/arangodb-core-tests/files/rbac-smoke.js` creates two databases and a
user, and binds the user to `managed:predefined:coredb-developer` through the
RBAC management API (`/_management/permissions`), scoped to one of the
databases and its collections. As that user it then

* writes and reads a document and runs an AQL query in the scoped database,
* is refused when creating a collection there (not part of the role),
* is refused when reading from the other database (not part of the scope).

It removes everything it created, also when it fails.

To add a test, put the script into `files/` and add a pod for it to
`templates/tests/`, with a `helm.sh/hook-weight` above -10 so that it runs
after the `wait-for-token` pod.

## Running a script without Kubernetes

The scripts take their configuration from the environment, so they also run
against the local stack of `tests/api/rbac/scripts` (one arangod plus the
authorization sidecar). That stack has no operator, hence no predefined roles:
create a role through the sidecar's management API and name it in `RBAC_ROLE`.

```
python3 tests/api/rbac/mkjwt.py superuser "$RBAC_WORK/jwt/-" > /tmp/admin.token

ARANGO_DEPLOYMENT_ENDPOINT=http://127.0.0.1:8529 \
ARANGO_TOKEN=/tmp/admin.token \
RBAC_MANAGEMENT_ENDPOINT=http://127.0.0.1:8108 \
RBAC_ROLE=<role> \
build/bin/arangosh -c none --javascript.startup-directory js \
    --server.endpoint none \
    --javascript.execute tests/platform/charts/arangodb-core-tests/files/rbac-smoke.js
```

## Running the chart in a local kind cluster

This is what the Jenkins job does, by hand. It needs Docker, kind, kubectl and
Helm, and uses published images, so it tests a commit CI has built images for
(`TAG` below, `<community sha7>_<enterprise sha7>`).

```
TAG=<community sha7>_<enterprise sha7>
OP_VER=1.4.8
REL=https://github.com/arangodb/kube-arangodb/releases/download/$OP_VER

kind create cluster --name rbac-it
kubectl apply -f https://github.com/cert-manager/cert-manager/releases/latest/download/cert-manager.yaml
kubectl -n cert-manager rollout status deployment --timeout=240s

# Operator with the gateway and RBAC enforced centrally and in arangod.
# These are the flags behind the job's rbac, rbac_enforced and rbac_coredb
# features.
kubectl create namespace arangodb
helm install -n arangodb operator $REL/kube-arangodb-enterprise-$OP_VER.tgz \
    --set webhooks.enabled=true --set certificate.enabled=true \
    --set 'operator.args={--deployment.feature.gateway=true,--deployment.feature.jwt-asymmetric-key=true,--deployment.feature.gateway-sidecar=true,--deployment.feature.central-services=true,--deployment.feature.rbac-enforced=true,--deployment.feature.rbac-coredb=true}'
kubectl -n arangodb rollout status deployment/arango-operator-operator

cat <<YAML | kubectl apply -f -
apiVersion: database.arangodb.com/v1
kind: ArangoDeployment
metadata:
  name: platform
  namespace: arangodb
spec:
  mode: Cluster
  image: public.ecr.aws/b0b8h2r4/arangodb/core-test:$TAG
  externalAccess:
    type: None
  dbservers:
    count: 2
  coordinators:
    count: 2
  gateway:
    enabled: true
    dynamic: true
  gateways:
    count: 1
YAML
```

Wait until `kubectl -n arangodb get arangodeployment platform -o yaml` shows
the conditions `GatewaySidecarEnabled` and `UpToDate` as `True`. The operator
restarts the coordinators once to point them at their sidecars; afterwards
their `server` container runs with `--server.external-rbac-service` and
`--server.harden=true`.

```
helm install -n arangodb storage $REL/platform-storage-$OP_VER.tgz \
    --set deployment.name=platform --set backend=seaweedfs

# Both charts, as ArangoPlatformChart and ArangoPlatformService.
REGISTRY=https://arangodb-platform-dev-chart-registry.s3.amazonaws.com
curl -sLo arangodb-core-rbac-permissions.tgz "$(curl -s $REGISTRY/index.yaml |
    grep -o 'https://.*/arangodb-core-rbac-permissions-.*\.tgz' | head -1)"
TESTS="$(tests/platform/package-chart.sh . 0.0.0-local "$TAG")"

CHARTS="arangodb-core-rbac-permissions:arangodb-core-rbac-permissions.tgz arangodb-core-tests:$TESTS"

for chart in $CHARTS; do
  cat <<YAML | kubectl apply -f -
apiVersion: platform.arangodb.com/v1beta1
kind: ArangoPlatformChart
metadata:
  name: ${chart%%:*}
  namespace: arangodb
spec:
  definition: $(base64 -w0 "${chart#*:}")
YAML
done
kubectl -n arangodb get arangoplatformcharts   # wait until both are READY

for chart in $CHARTS; do
  cat <<YAML | kubectl apply -f -
apiVersion: platform.arangodb.com/v1beta1
kind: ArangoPlatformService
metadata:
  name: ${chart%%:*}
  namespace: arangodb
spec:
  deployment:
    name: platform
  chart:
    name: ${chart%%:*}
  values:
    arangodb_platform:
      deployment:
        name: platform
YAML
done

kubectl -n arangodb get arangoplatformservices,arangopermissiontokens   # all READY
helm -n arangodb test arangodb-core-tests --timeout 5m
kubectl -n arangodb logs arangodb-core-tests-wait-for-token
kubectl -n arangodb logs arangodb-core-tests-rbac-smoke -c test
```

After changing a script, package the chart again, apply the
`ArangoPlatformChart` again, then delete and recreate the
`ArangoPlatformService` of the tests: operator 1.4.8 did not upgrade the
release when only the chart's content changed.

A second kind cluster on one machine can exhaust the inotify instances
(`kube-proxy` fails with `too many open files`); raise
`fs.inotify.max_user_instances` or stop the other cluster.

## Troubleshooting

* `helm test` fails with `admission webhook "pods.token.permission.arangodb.com"
  denied the request`: the chart's `ArangoPermissionToken` is not `Ready`.
  The `wait-for-token` pod waits for that before the test pods are created,
  so this means the token lost its readiness afterwards; see its conditions
  (`kubectl get arangopermissiontoken -o yaml`).
* The `wait-for-token` pod fails: the token did not become `Ready` within
  `token.readyTimeout` (300 s). Its log names the conditions that are not
  met.
* The script reports `got no access ... within 120s`: the role grants nothing.
  The predefined roles have no policies unless the
  `arangodb-core-rbac-permissions` service is installed for the deployment.
* Any request ends in `bad parameter` from `handleAuthorizationChecks`: arangod
  got an error from its sidecar. See `tests/api/rbac/rta/README.md`.
