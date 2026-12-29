# The image the gate runs in on the fleet's Actions runner (.gitea/workflows/gate.yaml; the runbook is README.md,
# beside this file). It began as the sdlc skill's `forge.py gate init` starter (gate scaffold 3); what follows the
# starter's list is oofs's.
#
# WHAT OOFS'S GATE NEEDS, and which step needs it:
#   gcc, libc6-dev, make, binutils   tools/check.sh: the library and tools, twice (-Os, and with the address and
#                                    undefined sanitizers, whose libraries come with gcc); ar and size
#   python3                          the tool tests and the table checks (standard library only)
#   docker-cli, docker-buildx        tools/fuse-check.sh (tools/check.sh fuse): it builds tools/docker/Dockerfile's
#                                    image and runs oofs-fuse's tests in a container with /dev/fuse, on the build
#                                    host's Docker, whose socket the job is given (`gate init --docker`; the
#                                    starter's "the docker command it then needs is installed here"). The job's own
#                                    container has no FUSE (oofs issue 19): only that container does (issue 21)
#
# WHAT A GATE IMAGE MUST CONTAIN, whatever else the project adds:
#   git and CA certificates          the checkout
#   python3                          the mark on the commit (standard library only)
#   sh, coreutils, and util-linux's  the gate step: `flock -w` is the wait in the host's lock's own queue.
#   flock, which has -w              Debian's base image has them. With a flock that has no -w (busybox's) the
#                                    job still runs but waits by tries, which queued gate.sh runs can starve.
# Then add what the gate's command needs (a compiler, an assembler, a test runner, a browser's libraries), in
# the one RUN below, and say here what and why. THIS FILE IS WHERE A PROJECT'S TOOLS GO: nothing is added to the
# fleet's gate tool, its image or a build host for one project's needs. Everything the gate needs is in this
# image: a job gets nothing else but the repository.
#
# AN OUTSIDE DOWNLOAD IS PINNED AND MADE HERE, when the image is built, not in each run: a version, a commit or
# a checksum that the RUN checks. No source is banned; an unpinned one is. (The gate's test asks someone to look
# at each new URL or dotted name in this file: URLS_HERE and SAYABLE_HERE in it.)
#
# THE IMAGE'S TAG IS THIS FILE'S SHA-256, all 64 hex digits, and the workflow builds it from this file alone, on
# docker's input, with no build context. So any change here, a comment too, makes a new tag and one build; and
# this file has one FROM, and no COPY, no ADD of a file and no bind mount (the gate's test holds that). The tag
# covers what comes in, so more comes in only in the two ways the workflow knows (the runbook has both):
# - files of the repository (a lock file, a pin file): named with `gate init --image-file`, they are the build's
#   whole context, and the tag covers each of them. Then COPY and a bind mount of the context are allowed;
# - private data (never a secret: those stay in the sealed store): with the variable GATE_DATA set, the build is
#   given it and a read-only key as BuildKit secrets, and a RUN here fetches the data, quietly:
#   `RUN --mount=type=secret,id=CI_DATA_KEY_ID --mount=type=secret,id=CI_DATA_KEY --mount=type=secret,id=GATE_DATA ...`.
#   The three are files under /run/secrets for that one RUN, are never an ARG or an ENV, and the RUN prints none of
#   them. The tag covers GATE_DATA's text.
# With `gate init --docker` the gate job has the build host's Docker socket: the docker command it then needs
# is installed here.
#
# How far it is pinned:
# - the base, by digest, through the build argument BASE. Its default is the public reference (Debian 13, trixie,
#   the slim variant; the digest is the multi-platform index), so this file builds anywhere as it is and names
#   no registry. The workflow's build gives `--build-arg BASE=<the registry>/ci/<the text after ARG BASE=>`: the
#   registry's own copy of the same manifest, so the digest is the same and docker checks it. It reads that text
#   with sed, so: ONE `ARG BASE=` line, at the start of a line, with no quotes, and one `FROM ${BASE}`. There is
#   no fall-back to Docker Hub: a base that is not in the registry's `ci` fails the build. To move to a new
#   digest, have it copied there first (the runbook says how), then change the line;
# - every Debian package, by the archive's state at one moment: apt reads only snapshot.debian.org at SNAPSHOT, so
#   the same file installs the same versions for as long as that service keeps the moment. No version is written
#   out package by package; the moment fixes them all, the dependencies included;
# - not pinned: the snapshot service being there. Without it a build fails; it never falls back.
# To move to newer packages, change SNAPSHOT (and the base's digest to one from about the same day).

ARG BASE=debian:trixie-slim@sha256:faa19aad47c2bab02ff384beff2e98af8a452d6a089015a639b502e123d48979
FROM ${BASE}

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
        git ca-certificates python3 \
        gcc libc6-dev make binutils docker-cli docker-buildx \
    && rm -rf /var/lib/apt/lists/*
