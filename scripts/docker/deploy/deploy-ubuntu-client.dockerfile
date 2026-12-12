# check=skip=InvalidDefaultArgInFrom
# (UBUNTU_DIGEST has no default on purpose: without the pins the build fails)
# Client-tools-only image (arangodb/client-tools-*): the same
# install tree as the server image, pruned of the server bits (arangod,
# the starter, rclone, server config/data/service files) by the CI job
# that builds this image — mirroring the TAR.GZ client bundle's contents
# (build-targz.sh).

# The base image and its packages are pinned in VERSIONS (PRODUCT_BASE_*);
# docker build gets them from scripts/ci/image-pins.sh base-args product and
# fails without them.
ARG UBUNTU_DIGEST
ARG UBUNTU_SNAPSHOT

# Build only: a CA bundle to fetch the snapshot over HTTPS (the base has
# none). The image gets ca-certificates from the snapshot.
FROM ubuntu:26.04@${UBUNTU_DIGEST} AS snapshot-ca
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get -o Acquire::Retries=10 update --error-on=any && \
    apt-get -o Acquire::Retries=10 install -y --no-install-recommends ca-certificates

# The Ubuntu part of the image: base and packages, no ArangoDB. The
# infrastructure pipeline builds this stage alone (--target os) to see what
# new product base pins change and to scan them.
FROM ubuntu:26.04@${UBUNTU_DIGEST} AS os
LABEL org.opencontainers.image.authors="hackers@arangodb.com"

ARG DEBIAN_FRONTEND=noninteractive
ARG UBUNTU_SNAPSHOT

# ca-certificates: ubuntu:26.04 ships no CA bundle.
# apt retries failed downloads. The update fails when an index could not be
# fetched (by default it only warns, and upgrade and install then silently
# work from an incomplete index). Update, upgrade and install are tried
# three times, two minutes apart.
RUN --mount=type=bind,from=snapshot-ca,source=/etc/ssl/certs/ca-certificates.crt,target=/run/snapshot-ca.crt \
    APT="apt-get -o Acquire::https::CaInfo=/run/snapshot-ca.crt -o Acquire::Retries=10 --snapshot ${UBUNTU_SNAPSHOT:?}" && \
    for attempt in 1 2 3; do \
      $APT update --error-on=any && \
      $APT upgrade -y && \
      $APT install -y --no-install-recommends ca-certificates && \
      break; \
      if [ "${attempt}" = 3 ]; then exit 1; fi; \
      sleep 120; \
    done && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

# The base ships Canonical's pebble outside any package, so apt never updates
# it, and the image does not use it.
RUN rm -rf /usr/bin/pebble /var/lib/pebble

FROM os

ARG arch

COPY ./install-client/ /

# Client tools need no privileges: run as a dedicated non-root user.
# The home directory is created so arangosh can persist
# .arangosh.history there.
RUN groupadd --system arangodb && \
    useradd --system --gid arangodb --create-home arangodb
USER arangodb

CMD [ "arangosh" ]
