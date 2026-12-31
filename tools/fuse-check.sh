#!/bin/sh
# fuse-check.sh: oofs-fuse's tests, which need /dev/fuse and libfuse 3, run in a Docker container so that nothing
# is installed here or on the host. It builds the image from tools/docker/Dockerfile (cached by Docker; tagged by
# the Dockerfile's hash), sends the working tree and a git bundle of HEAD into a container on stdin (no bind mount:
# nothing is written back, and nothing is owned by the container's root here), and there runs tools/fuse-tests.sh:
# oofs-fuse built, the smoke test, pjdfstest, fsx, the real workloads, the extended attributes kept by real
# programs, and oofs's OO-Single round trip, each ending with fsck.oofs clean.
#
#   tools/fuse-check.sh                    everything, quick fsx
#   tools/fuse-check.sh smoke fsx ...      only those parts: smoke, pjdfstest, fsx, workloads, xattrs, single
#   tools/fuse-check.sh cc65-lib1          the workloads with half of cc65 built on the volume (a run of its own)
#   tools/fuse-check.sh cc65-lib2          the workloads with the other half of cc65 built on the volume (the same)
#   tools/fuse-check.sh fsx-small1         fsx at length, a part a run: fsx-small1, fsx-small2, fsx-flush, fsx-big,
#                                          fsx-direct
#
# The container gets /dev/fuse and CAP_SYS_ADMIN, the least FUSE needs, runs without the host's AppArmor profile
# (which denies mount: oofs issue 21), has no network, and is removed when it exits (--rm); a mount inside it ends
# with it. Inside, the tests are bounded at 80 minutes, so that a job cut off at 90 leaves no container running on
# the host; the container is named and labelled oofs-fuse-check, and removed by a trap here if this script is
# stopped first (oofs issue 25). It is capped at a runner job's 12 cores, and at 4 GB of memory, as it runs beside
# the job's own container and not under its cap (oofs issue 29). On the fleet's runner it is the gate's word `fuse`
# (tools/check.sh fuse), on the build host's Docker.
# Tools/check.sh is the quick gate without Docker.
set -eu
cd "$(dirname "$0")/.."
start=$(date +%s)

hash=$(sha256sum tools/docker/Dockerfile | cut -c1-12)
image="oofs-fuse-check:$hash"
printf '== the image %s (tools/docker/Dockerfile)\n' "$image"
docker build -q -t "$image" tools/docker >/dev/null

tmp=$(mktemp -d)
name="oofs-fuse-check-${tmp##*.}"
cleanup() {
    docker rm -f "$name" >/dev/null 2>&1 || true
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'cleanup; exit 130' INT TERM
# the tracked and untracked files (not the ignored: build/), and HEAD as a bundle for the git clone workload
git -c safe.directory='*' ls-files -z -co --exclude-standard | tar --null -cf "$tmp/src.tar" -T -
if [ "$(git -c safe.directory='*' rev-parse --is-shallow-repository)" = true ]; then
    # (oofs issue 21) a shallow checkout (a runner job's is one commit) has HEAD without its parents, and a bundle of
    # it does not clone. So the bundle is of one commit with no parent, made from HEAD's tree in a repository of its
    # own in $tmp that borrows this one's objects: this repository's refs, objects and working tree stay as they were
    git -c init.defaultBranch=main init -q --bare "$tmp/one.git"
    git -c safe.directory='*' rev-parse --path-format=absolute --git-path objects \
        > "$tmp/one.git/objects/info/alternates"
    when=$(git -c safe.directory='*' log -1 --format=%cI HEAD)
    one=$(GIT_AUTHOR_NAME=fuse-check GIT_AUTHOR_EMAIL=fuse-check@localhost GIT_AUTHOR_DATE="$when" \
        GIT_COMMITTER_NAME=fuse-check GIT_COMMITTER_EMAIL=fuse-check@localhost GIT_COMMITTER_DATE="$when" \
        git -C "$tmp/one.git" commit-tree "$(git -c safe.directory='*' rev-parse 'HEAD^{tree}')" -m "HEAD's tree")
    git -C "$tmp/one.git" update-ref refs/heads/main "$one"
    git -C "$tmp/one.git" symbolic-ref HEAD refs/heads/main
    git -C "$tmp/one.git" bundle create "$tmp/oofs.bundle" HEAD main 2>/dev/null
else
    git -c safe.directory='*' bundle create "$tmp/oofs.bundle" HEAD 2>/dev/null
fi
tar -rf "$tmp/src.tar" -C "$tmp" oofs.bundle

printf '== the tests, in the container\n'
# apparmor=unconfined: Debian 13's default AppArmor profile denies mount whatever the capability (oofs issue 21)
# timeout 80m: the job's limit is 90 minutes, and a container started through the host's socket outlives the job
# --cpus 12 and --memory 4g: a runner job is capped at 12 cores and 14 GB, and this container, started through the
# host's socket, is not under the job's cap (oofs issue 29); tools/fuse-tests.sh sizes its builds by the cores.
# 4 GB is room above the container's peak in the longest parts on the runner (page cache included: 509 MiB in
# cc65-lib1's run 298, 548 MiB in cc65-lib2's run 299), and with the job's own container (about 510 MiB in both)
# well within the job's 14 GB. No swap beyond it
docker run --rm -i --name "$name" --label oofs-fuse-check=1 \
    --cpus 12 --memory 4g --memory-swap 4g \
    --device /dev/fuse --cap-add SYS_ADMIN --security-opt apparmor=unconfined --network none \
    "$image" \
    sh -c 'mkdir -p /src && tar -xf - -C /src && exec timeout -k 1m 80m sh /src/tools/fuse-tests.sh "$@"' fuse-tests "$@" \
    < "$tmp/src.tar"

if [ -r /sys/fs/cgroup/memory.peak ]; then
    # this side's peak (on the runner, the job's container's), beside the FUSE container's that fuse-tests.sh
    # prints: figures reported for the container's cap, not checked (oofs issue 29)
    printf 'fuse-check.sh: this side'"'"'s peak memory %s MiB\n' "$(( $(cat /sys/fs/cgroup/memory.peak) / 1048576 ))"
fi
printf '\nfuse-check.sh: all passed in %ss\n' "$(( $(date +%s) - start ))"
