===build fresh docker images for the CI===
- edit the docker container definitions in this folder
- run the infrastructure pipeline with the `rebuild-images` parameter set to
  `test` (test runner + driver images), `build` (Ubuntu compiler image), or
  `all` (both); `pin-images-base` re-pins their Ubuntu base, `pin-product-base`
  the product images' base with them.
- the pipeline builds and pushes the images, then automatically commits the
  updated image tags back to the triggering branch (the `default` values in
  `.circleci/config.yml`, `.circleci/base_config.yml`, and — for the build
  image — `.circleci/nightly_packages.yml` and
  `.circleci/base_nightly_packages.yml`). No manual tag editing is needed.
- images already built for the current commit are skipped, so re-running the
  pipeline on the same commit is a no-op.

push the PR, merge it - done.

===what the images are built from===
Everything is pinned, so a rebuild changes only what was updated on purpose:
- Ubuntu base and packages: the `ubuntu:<version>` digest and Ubuntu archive
  snapshot VERSIONS pins (`BUILD_BASE_*`, `TEST_BASE_*`, see
  `scripts/ci/image-pins.sh`). A rebuild keeps them, so GCC, glibc and the
  other Ubuntu packages stay as they are; with `pin-images-base` it pins the
  current ones and commits them with the image digests. That is how base and
  security updates get in. The images built on the test image use its
  snapshot.
- clang: the exact apt.llvm.org build (`LLVM_VERSION`, signing key in
  `apt.llvm.org.asc`). A rebuild fails once apt.llvm.org replaced that build;
  then update it in the build and test Dockerfiles.
- downloads (OpenSSL, sccache, Prometheus, Node, yarn, Maven, delve, driver
  sources): version and SHA-256 (or commit) in the Dockerfiles; update both.
- OpenSSL FIPS provider: compiled in the build image only, from VERSIONS
  `OPENSSL_FIPS_VERSION` and `OPENSSL_FIPS_SHA256` of its source tarball
  (OpenSSL GitHub release, passed to docker build by
  `image-pins.sh fips-args`). The FIPS server images and the use-fips test
  jobs take it from there. Update the version in
  `LICENSES-OTHER-COMPONENTS.md` and `CONTRIBUTING.md` with them.
- pip packages: `requirements.txt` with hashes, made from `requirements.in` by
  `pip-lock.sh <dir>`; rerun it to update.
- product images (`deploy`): VERSIONS `PRODUCT_BASE_*`, re-pinned by the
  infrastructure pipeline with `pin-product-base`: alone with `rebuild-images`
  set to `none`, else in the commit of the rebuilt images.
