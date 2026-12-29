#!/bin/sh
# fuse-check.sh: oofs-fuse's tests, which need /dev/fuse and libfuse 3, run in a Docker container so that nothing
# is installed here or on the host. It builds the image from tools/docker/Dockerfile (cached by Docker; tagged by
# the Dockerfile's hash), sends the working tree and a git bundle of HEAD into a container on stdin (no bind mount:
# nothing is written back, and nothing is owned by the container's root here), and there runs tools/fuse-tests.sh:
# oofs-fuse built, the smoke test, pjdfstest, fsx, the real workloads, the extended attributes kept by real
# programs, and oofs's OO-Single round trip, each ending with fsck.oofs clean.
#
#   tools/fuse-check.sh                    everything, quick fsx
#   tools/fuse-check.sh --long             fsx at length too
#   tools/fuse-check.sh smoke fsx ...      only those parts: smoke, pjdfstest, fsx, workloads, xattrs, single
#
# The container gets /dev/fuse and CAP_SYS_ADMIN, the least FUSE needs, runs without the host's AppArmor profile
# (which denies mount: oofs issue 21), has no network, and is removed when it exits (--rm); a mount inside it ends
# with it. On the fleet's runner it is the gate's word `fuse` (tools/check.sh fuse), on the build host's Docker.
# Tools/check.sh is the quick gate without Docker.
set -eu
cd "$(dirname "$0")/.."
start=$(date +%s)

hash=$(sha256sum tools/docker/Dockerfile | cut -c1-12)
image="oofs-fuse-check:$hash"
printf '== the image %s (tools/docker/Dockerfile)\n' "$image"
docker build -q -t "$image" tools/docker >/dev/null

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT INT TERM
# the tracked and untracked files (not the ignored: build/), and HEAD as a bundle for the git clone workload
git -c safe.directory='*' ls-files -z -co --exclude-standard | tar --null -cf "$tmp/src.tar" -T -
git -c safe.directory='*' bundle create "$tmp/oofs.bundle" HEAD 2>/dev/null
tar -rf "$tmp/src.tar" -C "$tmp" oofs.bundle

printf '== the tests, in the container\n'
# apparmor=unconfined: Debian 13's default AppArmor profile denies mount whatever the capability (oofs issue 21)
docker run --rm -i --device /dev/fuse --cap-add SYS_ADMIN --security-opt apparmor=unconfined --network none \
    "$image" \
    sh -c 'mkdir -p /src && tar -xf - -C /src && exec sh /src/tools/fuse-tests.sh "$@"' fuse-tests "$@" \
    < "$tmp/src.tar"

printf '\nfuse-check.sh: all passed in %ss\n' "$(( $(date +%s) - start ))"
