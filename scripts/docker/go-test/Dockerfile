FROM public.ecr.aws/b0b8h2r4/test-ubuntu:latest
LABEL org.opencontainers.image.authors="hackers@arango.ai"

ARG arch
# go verifies the module against the Go checksum database
ARG DELVE_VERSION="v1.27.2"

RUN apt-get update --fix-missing && \
    apt-get install -y golang git && \
    apt-get update && \
    apt-get upgrade -y && \
    rm -rf /var/cache/apt/archives /var/lib/apt/lists && \
    go install github.com/go-delve/delve/cmd/dlv@${DELVE_VERSION}

