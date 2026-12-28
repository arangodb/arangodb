# check=skip=InvalidDefaultArgInFrom
# (UBUNTU_DIGEST has no default on purpose: without the pins the build fails)
# Server-only image (arangodb/core-*): arangod, the starter and rclone.
# Client tools (arangosh, arangodump, ...) are not part of this image;
# they live in the client-tools image (deploy-ubuntu-client.dockerfile).
# The CI job that builds this image prunes them from the install tree.

# The base image and its packages are pinned in VERSIONS (PRODUCT_BASE_*);
# docker build gets them from scripts/ci/image-pins.sh base-args product and
# fails without them.
ARG UBUNTU_DIGEST
ARG UBUNTU_SNAPSHOT

# 1: the FIPS image (arangodb/core-fips-preview), server-1 below.
ARG USE_FIPS=0
# USE_FIPS=1 only: the image providing /opt/lib/ossl-modules/fips.so (the
# build image). Not needed otherwise; a FIPS build without it fails at the
# COPY of fips.so below.
ARG ARANGO_BUILD_IMAGE

# USE_FIPS=0: empty payload
FROM scratch AS fips-0
WORKDIR /fips-files

# USE_FIPS=1: fips provider + config
FROM ${ARANGO_BUILD_IMAGE:-scratch} AS fips-1-build
FROM scratch AS fips-1
COPY --from=fips-1-build /opt/lib/ossl-modules/fips.so /fips-files/lib/ossl-modules/fips.so
COPY fips-only.cnf /fips-files/ssl/fips-only.cnf

# COPY --from does not expand variables; FROM does (global ARGs only).
FROM fips-${USE_FIPS} AS fips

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

ARG UBUNTU_SNAPSHOT

ENV DEBIAN_FRONTEND=noninteractive

# apt retries failed downloads. The update fails when an index could not be
# fetched (by default it only warns, and upgrade and install then silently
# work from an incomplete index). Update, upgrade and install are tried
# three times, two minutes apart.
RUN --mount=type=bind,from=snapshot-ca,source=/etc/ssl/certs/ca-certificates.crt,target=/run/snapshot-ca.crt \
    APT="apt-get -o Acquire::https::CaInfo=/run/snapshot-ca.crt -o Acquire::Retries=10 --snapshot ${UBUNTU_SNAPSHOT:?}" && \
    for attempt in 1 2 3; do \
      $APT update --error-on=any && \
      $APT upgrade -y && \
      $APT install -y --no-install-recommends \
          pwgen \
          numactl \
          elfutils \
          ca-certificates \
          openssl \
          wget && \
      break; \
      if [ "${attempt}" = 3 ]; then exit 1; fi; \
      sleep 120; \
    done && \
    apt-get clean && \
    rm -rf /var/lib/apt/lists/*

# The base ships Canonical's pebble outside any package, so apt never updates
# it, and the image does not use it.
RUN rm -rf /usr/bin/pebble /var/lib/pebble

# USE_FIPS=0: the image. USE_FIPS=1: server-1 below takes its files from here.
FROM os AS server-0

ARG arch

COPY ./install/ /
COPY setup.sh /setup.sh
RUN /setup.sh && rm /setup.sh

# Adjust TZ by default since tzdata package isn't present (BTS-913)
RUN echo "UTC" > /etc/timezone

# FIPS files (only populated when USE_FIPS=1)
COPY --from=fips /fips-files/ /opt/

# USE_FIPS=1: generate fipsmodule.cnf here, not in the entrypoint, so that the
# image also works when arangod is started directly (e.g. by the Kubernetes
# operator) and with a read-only root filesystem. With -self_test_onload the
# file only holds the settings and the checksum of fips.so (the self-tests run
# on every load), so it is the same on every machine.
RUN if [ -f /opt/lib/ossl-modules/fips.so ]; then \
      openssl fipsinstall -pedantic -self_test_onload \
          -module /opt/lib/ossl-modules/fips.so \
          -out /opt/ssl/fipsmodule.cnf; \
    fi

# The following is magic for unholy OpenShift security business.
# Containers in OpenShift by default run with a random UID but with GID 0,
# and we want that they can access the database and doc directories even
# without a volume mount:
RUN chgrp 0 /var/lib/arangodb4 && \
    chmod 775 /var/lib/arangodb4

COPY entrypoint-ubuntu.sh /entrypoint.sh
RUN ["chmod", "+x", "/entrypoint.sh"]
ENTRYPOINT [ "/entrypoint.sh" ]

EXPOSE 8529
CMD [ "arangod" ]

# USE_FIPS=1: only ArangoDB and the packages it needs, no shell and no package
# manager. FIPS is on in arangod.conf, so it does not depend on how arangod is
# started. arangod listens on localhost, because without the entrypoint nothing
# refuses an empty root password.
FROM server-0 AS server-1-files
# glibc loads libgcc_s.so.1 at runtime (pthread_exit), its license is in
# gcc-*-base. The loop skips documentation that the packages list and the
# Ubuntu base leaves out.
RUN --mount=type=bind,source=install,target=/install \
    sed -i 's~^endpoint = .*~endpoint = tcp://127.0.0.1:8529\nfips-enable = true~' /etc/arangodb4/arangod.conf && \
    packages="base-files ca-certificates libc6 libgcc-s1 $(dpkg-query -W -f '${Package} ' 'gcc-*-base')" && \
    mkdir -p /rootfs/var/lib/dpkg && \
    dpkg-query -s ${packages} > /rootfs/var/lib/dpkg/status && \
    { dpkg-query -L ${packages} && \
      find /install -printf '/%P\n' && \
      find /etc/group /etc/nsswitch.conf /etc/passwd /etc/ssl/certs /etc/timezone /opt; \
    } > /files && \
    while read -r path; do \
      if [ -L "${path}" ] || [ -f "${path}" ]; then \
        cp -a --parents "${path}" /rootfs; \
      elif [ -d "${path}" ]; then \
        install -d -m "$(stat -c %a "${path}")" "/rootfs${path}"; \
      fi || exit 1; \
    done < /files

FROM scratch AS server-1
LABEL org.opencontainers.image.authors="hackers@arangodb.com"
# arangod finds rclone-arangodb through PATH
ENV PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
COPY --from=server-1-files /rootfs/ /
EXPOSE 8529
CMD [ "arangod" ]

FROM server-${USE_FIPS}
