# The image the gate runs in on the fleet's Actions runner (.gitea/workflows/gate.yaml; the runbook is README.md,
# beside this file). It holds what tools/check.sh needs and what the workflow's own steps need, and nothing else:
#
#   tools/check.sh       gcc with the address and undefined sanitizers' libraries, the C library's headers, make,
#                        binutils (ar, size), python3 (the tool tests and the table checks: standard library only)
#   the workflow's steps git and CA certificates (the checkout), python3 (the mark on the commit), and from the base
#                        image: sh, bash, coreutils and util-linux's flock, which has -w (the wait in the lock's queue)
#
# No FUSE and no Docker: oofs-fuse's tests are tools/fuse-check.sh's, in tools/docker/Dockerfile's image.
#
# THE IMAGE'S TAG IS THIS FILE'S SHA-256, all 64 hex digits, and the workflow builds it from this file alone, with
# no build context. So any change here, a comment too, makes a new tag and one build; and this file has one FROM,
# and no COPY, ADD or mount (tests/test_gate.py holds that). If it ever must, the tag has to cover what comes in.
#
# What a build fetches, and from where:
# - the base, from Docker Hub, without a login: once for each build host and base digest. A host that does not
#   have it yet and cannot reach Docker Hub, or is over its limit for pulls without a login, fails the build;
# - the packages, from Debian's snapshot archive, over HTTP.
#
# How far it is pinned:
# - the base, by digest (Debian 13, trixie, the slim variant; the digest is the multi-platform index);
# - every Debian package, by the archive's state at one moment: apt reads only snapshot.debian.org at SNAPSHOT, so
#   the same file installs the same versions for as long as that service keeps the moment. Debian's own archive
#   cannot do this: it drops a version when a newer one arrives. No version is written out package by package;
#   the moment fixes them all, the dependencies included.
# - not pinned: the snapshot service and Docker Hub being there. Without one a build fails; it never falls back.
# To move to newer packages, change SNAPSHOT (and the base's digest to one from about the same day).

FROM debian:trixie-slim@sha256:faa19aad47c2bab02ff384beff2e98af8a452d6a089015a639b502e123d48979

ARG SNAPSHOT=20261226T000000Z
ARG DEBIAN_FRONTEND=noninteractive
# The base has no CA certificates yet, so the archive is read over plain HTTP: apt checks every index against
# Debian's signing keys, which are in the base. A snapshot's indexes are past their Valid-Until by design.
RUN rm -f /etc/apt/sources.list.d/* /etc/apt/sources.list \
    && printf '%s\n' \
        "deb http://snapshot.debian.org/archive/debian/$SNAPSHOT trixie main" \
        "deb http://snapshot.debian.org/archive/debian/$SNAPSHOT trixie-updates main" \
        "deb http://snapshot.debian.org/archive/debian-security/$SNAPSHOT trixie-security main" \
        > /etc/apt/sources.list \
    && apt-get -o Acquire::Check-Valid-Until=false -o Acquire::Retries=3 update \
    && apt-get install -y --no-install-recommends \
        gcc libc6-dev make binutils python3 git ca-certificates \
    && rm -rf /var/lib/apt/lists/*
