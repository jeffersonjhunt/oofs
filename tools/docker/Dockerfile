# The image tools/fuse-check.sh builds and runs oofs-fuse's tests in: libfuse 3, the FUSE tools, attr (setfattr
# and getfattr, for the extended attributes' tests), and the test suites built from their public sources at pinned
# commits. Nothing here is installed on the host; the container is run with --device /dev/fuse --cap-add SYS_ADMIN
# and nothing more (README.md, "Mounting on Linux").
#
# The base is pinned by digest (Debian 13, trixie). Debian's packages come from its archive at build time.

FROM debian:trixie@sha256:9c6e381421d0f48d1b8133e573f33c185ee16cbf505eda9c4a8a4791b25ea8a6

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential pkg-config python3 libfuse3-dev fuse3 attr \
        git ca-certificates curl autoconf automake libtool libtool-bin \
        xfslibs-dev uuid-dev libacl1-dev libattr1-dev libaio-dev libgdbm-dev libcap-dev gawk \
        perl xz-utils \
    && rm -rf /var/lib/apt/lists/*

# Fetch one commit of a public repository into a directory.
RUN printf '%s\n' '#!/bin/sh' 'set -eu' 'mkdir -p "$3" && cd "$3" && git init -q && git remote add origin "$1"' \
        'git fetch -q --depth 1 origin "$2" && git checkout -q FETCH_HEAD' > /usr/local/bin/fetch-commit \
    && chmod +x /usr/local/bin/fetch-commit

# pjdfstest: POSIX conformance of a file system, run with prove.
ARG PJDFSTEST_URL=https://github.com/pjd/pjdfstest
ARG PJDFSTEST_COMMIT=85a8aea9e685999ef0540392fd80535f873d7ff7
RUN fetch-commit "$PJDFSTEST_URL" "$PJDFSTEST_COMMIT" /opt/pjdfstest \
    && cd /opt/pjdfstest && autoreconf -ifs && ./configure && make -j"$(nproc)" pjdfstest

# fsx, from xfstests: random reads, writes and truncates checked against a copy in memory.
ARG XFSTESTS_URL=https://git.kernel.org/pub/scm/fs/xfs/xfstests-dev.git
ARG XFSTESTS_COMMIT=df16c93a89d3a2f47cacf75c52c3d46a4fb06b93
RUN fetch-commit "$XFSTESTS_URL" "$XFSTESTS_COMMIT" /opt/xfstests \
    && cd /opt/xfstests && make configure && ./configure \
    && make -C lib -j"$(nproc)" && make -C ltp -j"$(nproc)" fsx \
    && install -m 755 ltp/fsx /usr/local/bin/fsx

# cc65's source, built on a mounted volume by the workload test (not here).
ARG CC65_URL=https://github.com/cc65/cc65
ARG CC65_COMMIT=6f4d60001d9a40cd91010b354eca4538e83d7ca9
RUN fetch-commit "$CC65_URL" "$CC65_COMMIT" /tmp/cc65 \
    && tar -C /tmp --exclude=.git -cJf /opt/cc65.tar.xz cc65 && rm -rf /tmp/cc65

WORKDIR /src
