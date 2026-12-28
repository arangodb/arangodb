FROM public.ecr.aws/b0b8h2r4/test-ubuntu:latest AS pip-env
LABEL org.opencontainers.image.authors="hackers@arangodb.com"

ARG arch

RUN apt-get update --fix-missing && \
    apt-get install -y wget git python3 python3-pytest python3-pytest-asyncio python3-multidict python3-aiohttp python3-aiofiles && \
    apt-get update && \
    apt-get upgrade -y && \
    rm -rf /var/cache/apt/archives /var/lib/apt/lists

FROM pip-env
# What the python driver tests need on top of the apt packages, at the
# versions and hashes of requirements.txt (made from requirements.in by
# scripts/docker/pip-lock.sh)
COPY requirements.txt /tmp/requirements.txt
RUN pip3 install --break-system-packages --require-hashes --no-cache-dir -r /tmp/requirements.txt && \
    rm /tmp/requirements.txt
