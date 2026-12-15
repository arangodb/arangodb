FROM public.ecr.aws/b0b8h2r4/test-ubuntu:latest
LABEL org.opencontainers.image.authors="hackers@arango.ai"

ARG arch
ARG NODE_VERSION="22.22.3"
ARG NODE_SHA256_AMD64="c7a10d6816da8eaaa7534dd73c71c6e2b2c391dbbf845e364902d156615dd1b8"
ARG NODE_SHA256_ARM64="cc8bc82b2dd0b595c3b95a4c3c9c8c350907cff011afbdee3d1379e812e1e3e3"
ARG YARN_VERSION="1.22.22"
ARG YARN_SHA256="c17d3797fb9a9115bf375e31bfd30058cac6bc9c3b8807a3d8cb2094794b51ca"
RUN apt-get update --fix-missing && \
    apt-get install -y curl git && \
    apt-get update && \
    apt-get upgrade -y && \
    rm -rf /var/cache/apt/archives /var/lib/apt/lists && \
    case "${arch}" in \
      amd64) NODE_ARCH=x64; NODE_SHA256="${NODE_SHA256_AMD64}" ;; \
      arm64) NODE_ARCH=arm64; NODE_SHA256="${NODE_SHA256_ARM64}" ;; \
      *) echo "unsupported arch '${arch}'"; exit 1 ;; \
    esac && \
    curl -fsSL -o /tmp/node.tar.gz "https://nodejs.org/dist/v${NODE_VERSION}/node-v${NODE_VERSION}-linux-${NODE_ARCH}.tar.gz" && \
    echo "${NODE_SHA256}  /tmp/node.tar.gz" | sha256sum -c - && \
    tar xzf /tmp/node.tar.gz -C /usr/local --strip-components=1 --no-same-owner && \
    curl -fsSL -o /tmp/yarn.tgz "https://registry.npmjs.org/yarn/-/yarn-${YARN_VERSION}.tgz" && \
    echo "${YARN_SHA256}  /tmp/yarn.tgz" | sha256sum -c - && \
    npm install -g /tmp/yarn.tgz && \
    rm /tmp/node.tar.gz /tmp/yarn.tgz && \
    node --version && \
    yarn --version
