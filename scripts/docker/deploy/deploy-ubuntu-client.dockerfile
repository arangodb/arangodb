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
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates

FROM ubuntu:26.04@${UBUNTU_DIGEST}
LABEL org.opencontainers.image.authors="hackers@arangodb.com"

ARG arch
ARG DEBIAN_FRONTEND=noninteractive
ARG UBUNTU_SNAPSHOT

# ca-certificates: ubuntu:26.04 ships no CA bundle.
RUN --mount=type=bind,from=snapshot-ca,source=/etc/ssl/certs/ca-certificates.crt,target=/run/snapshot-ca.crt \
    APT="apt-get -o Acquire::https::CaInfo=/run/snapshot-ca.crt --snapshot ${UBUNTU_SNAPSHOT:?}" && \
    $APT update && \
    $APT upgrade -y && \
    $APT install -y --no-install-recommends ca-certificates && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

COPY ./install-client/ /

# Client tools need no privileges: run as a dedicated non-root user.
# The home directory is created so arangosh can persist
# .arangosh.history there.
RUN groupadd --system arangodb && \
    useradd --system --gid arangodb --create-home arangodb
USER arangodb

CMD [ "arangosh" ]
