# check=skip=InvalidDefaultArgInFrom
# (UBUNTU_DIGEST has no default on purpose: without the pins the build fails)
# The Ubuntu base and its packages are pinned in VERSIONS (TEST_BASE_*);
# docker build gets them from scripts/ci/image-pins.sh base-args test and fails
# without them. The suite images are built on this one and use its snapshot.
ARG UBUNTU_DIGEST
ARG UBUNTU_SNAPSHOT
# The exact apt.llvm.org build, as in ../build/linux/Dockerfile.*
ARG LLVM_VERSION="1:22.1.8~++20260714015917+ca7933e47d3a-1~exp1~20260714135927.17"

# Build only: a CA bundle to fetch the snapshot over HTTPS (the base has none).
FROM ubuntu:26.04@${UBUNTU_DIGEST} AS snapshot-ca
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates

# The base of all stages: apt fetches from the pinned snapshot, also later in
# the image and in images built on it.
FROM ubuntu:26.04@${UBUNTU_DIGEST} AS base
ARG UBUNTU_DIGEST
ARG UBUNTU_SNAPSHOT
ARG DEBIAN_FRONTEND=noninteractive
LABEL com.arangodb.ubuntu.digest="${UBUNTU_DIGEST}" \
      com.arangodb.ubuntu.snapshot="${UBUNTU_SNAPSHOT}"
RUN --mount=type=bind,from=snapshot-ca,source=/etc/ssl/certs/ca-certificates.crt,target=/run/snapshot-ca.crt \
    echo "APT::Snapshot \"${UBUNTU_SNAPSHOT:?}\";" > /etc/apt/apt.conf.d/50snapshot && \
    apt-get -o Acquire::https::CaInfo=/run/snapshot-ca.crt update && \
    apt-get -o Acquire::https::CaInfo=/run/snapshot-ca.crt install -y --no-install-recommends ca-certificates && \
    rm -rf /var/lib/apt/lists/*

# OpenSSL FIPS provider for use-fips pipelines, from the source VERSIONS pins
# (scripts/ci/image-pins.sh fips-args), like build_fips in
# ../build/linux/tools/install.sh (the build image, which provides it to the
# FIPS server images); built here because the infrastructure pipeline builds
# the test and build images independently.
FROM base AS fips
RUN apt-get update && \
    apt-get install -y --no-install-recommends ca-certificates curl gcc libc6-dev make perl && \
    rm -rf /var/lib/apt/lists/*
ARG OPENSSL_FIPS_VERSION
ARG OPENSSL_FIPS_SHA256
RUN cd /tmp && \
    version="${OPENSSL_FIPS_VERSION:?}" && \
    sha256="${OPENSSL_FIPS_SHA256:?}" && \
    curl -fsSL -o openssl-${version}.tar.gz https://github.com/openssl/openssl/releases/download/openssl-${version}/openssl-${version}.tar.gz && \
    echo "${sha256}  openssl-${version}.tar.gz" | sha256sum -c - && \
    tar xzf openssl-${version}.tar.gz && \
    cd openssl-${version} && \
    ./config --prefix=/opt enable-fips && \
    make -j"$(nproc)" && \
    mkdir -p /opt/lib/ossl-modules && \
    cp providers/fips.so /opt/lib/ossl-modules/

# The image's packages; pip-env is where scripts/docker/pip-lock.sh resolves
# requirements.in.
FROM base AS pip-env
LABEL org.opencontainers.image.authors=hackers@arango.ai

ARG CLANG_VERSION=22
ARG LLVM_VERSION

RUN apt-get update --fix-missing && \
    apt-get install -y software-properties-common net-tools gnupg2 wget bzip2 && \
    apt-get update && \
    apt-get upgrade -y

COPY ./llvm.sources /etc/apt/sources.list.d/llvm.sources
COPY ./apt.llvm.org.asc /etc/apt/keyrings/apt.llvm.org.asc

RUN apt-get update && \
    apt-get install -y --no-install-recommends python3 \
    7zip gdb tzdata curl jq binutils gcc \
    llvm-${CLANG_VERSION}=${LLVM_VERSION} libatomic1 net-tools \
    libc6 libstdc++6 \
    libomp-${CLANG_VERSION}-dev=${LLVM_VERSION} liblapack-dev libopenblas-dev gfortran wget sed \
    python3 python3-pip openssl && \
    apt-get autoremove -y --purge && \
    apt-get clean -y && \
    rm -rf /var/lib/apt/lists/*

FROM pip-env

ARG arch
ARG PROMETHEUS_VERSION="3.16.0"
ARG PROMETHEUS_SHA256="68727009472a2c02e1ff7f062fd5b3e637285bffc8fc2d340c76fb449d6e0f34"

# Python tools at the versions and hashes of requirements.txt (made from
# requirements.in by scripts/docker/pip-lock.sh)
COPY requirements.txt /tmp/requirements.txt
RUN pip3 install --break-system-packages --require-hashes --no-cache-dir -r /tmp/requirements.txt && \
    rm /tmp/requirements.txt

# FIPS provider set up the way --server.fips-enable expects it (fixed paths,
# see lib/Ssl/FipsFeature.cpp). Inert unless a USE_FIPS arangod is started
# with that option (use-fips pipelines).
COPY --from=fips /opt/lib/ossl-modules/fips.so /opt/lib/ossl-modules/fips.so
COPY fips-only.cnf /opt/ssl/fips-only.cnf
RUN openssl fipsinstall -pedantic -module /opt/lib/ossl-modules/fips.so -out /opt/ssl/fipsmodule.cnf

RUN if [ "$arch" = "amd64" ]; then \
        curl -fsSL -o /tmp/prometheus.tar.gz "https://github.com/prometheus/prometheus/releases/download/v${PROMETHEUS_VERSION}/prometheus-${PROMETHEUS_VERSION}.linux-amd64.tar.gz" && \
        echo "${PROMETHEUS_SHA256}  /tmp/prometheus.tar.gz" | sha256sum -c - && \
        tar xzf /tmp/prometheus.tar.gz -C /tmp "prometheus-${PROMETHEUS_VERSION}.linux-amd64/promtool" && \
        strip -s "/tmp/prometheus-${PROMETHEUS_VERSION}.linux-amd64/promtool" && \
        mv "/tmp/prometheus-${PROMETHEUS_VERSION}.linux-amd64/promtool" /usr/local/bin/promtool && \
        rm -rf /tmp/prometheus.tar.gz "/tmp/prometheus-${PROMETHEUS_VERSION}.linux-amd64"; \
    fi
COPY VERSIONS .
COPY ARANGO-VERSION .
# rclone, verified against the checksum VERSIONS pins for the packages
RUN set -e; \
  if [ "$arch" = "amd64" ]; then \
    arch="amd64"; KEY=AMD64; \
  else \
    arch="arm64"; KEY=ARM64; \
  fi; \
RCLONE_REV="v$(grep RCLONE_VERSION VERSIONS|sed -e 's;RCLONE_VERSION ";;' -e 's;";;')"; \
GO_VERSION="golang-$(grep RCLONE_GO VERSIONS|sed -e 's;RCLONE_GO ";;' -e 's;";;')"; \
ARANGO_VERSION="$(grep -Eo '^[0-9]+\.[0-9]+' ARANGO-VERSION)"; \
SHA256="$(sed -n "s/^RCLONE_SHA256_${KEY} \"\([0-9a-f]\{64\}\)\"$/\1/p" VERSIONS)"; \
URL="https://github.com/arangodb/rclone-arangodb/releases/download/${GO_VERSION}/${GO_VERSION}_${ARANGO_VERSION}_${RCLONE_REV}_rclone-arangodb-linux-$arch"; \
echo "${URL}"; \
wget -O /sbin/rclone-arangodb "${URL}"; \
echo "${SHA256}  /sbin/rclone-arangodb" | sha256sum -c -; \
chmod +x /sbin/rclone-arangodb

CMD [ "bash" ]
