This folder is intended to have resources to build docker images necessary for CI
=================================================================================

- The folder named `linux` is the Ubuntu-based docker build image (Linux docker mutiarch manifest based on x86-64 and arm64v8 images)
- The folder named `windows` is the Windows-base docker build image (Windows docker x86-64 image)

Linux image
-----------

- `linux/Dockerfile.x86-64` and `linux/Dockerfile.arm64` build the multi-arch
  `public.ecr.aws/b0b8h2r4/arangodb/ubuntubuildarangodb-<MAJOR><MINOR>` image,
  copied to Docker Hub as `arangodb/ubuntubuildarangodb-<MAJOR><MINOR>` for oskar
- The infrastructure pipeline builds, pins and commits it (see `../README.md`);
  `linux/Makefile` builds it locally with the pins of `VERSIONS`

Windows image requirements
--------------------------

- TODO
