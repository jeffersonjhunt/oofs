#!/bin/sh
# fuse-probe.sh: (oofs issue 19, a probe, not a test) what a runner job has for FUSE: /dev/fuse, the
# capabilities, and whether the kernel lets this process mount a FUSE filesystem (a raw mount(2) with an fd on
# /dev/fuse: no libfuse needed). With Docker (a job of `gate init --docker`), the same in a container started
# with --device /dev/fuse --cap-add SYS_ADMIN, as tools/fuse-check.sh starts one.
echo "== id: $(id)"
echo "== kernel: $(uname -r)"
echo "== /dev/fuse: $(ls -l /dev/fuse 2>&1)"
grep -E '^Cap(Eff|Bnd)' /proc/self/status
echo "== in /proc/filesystems: $(grep -w fuse /proc/filesystems || echo 'no fuse')"
echo "== seccomp: $(grep -E '^(Seccomp|NoNewPrivs)' /proc/self/status | tr '\n' ' ')"
python3 - <<'PY'
import ctypes, os, errno
libc = ctypes.CDLL(None, use_errno=True)
try:
    fd = os.open("/dev/fuse", os.O_RDWR)
except OSError as e:
    print("== open /dev/fuse: refused:", e); raise SystemExit
print("== open /dev/fuse: ok, fd", fd)
os.makedirs("/tmp/fuseprobe", exist_ok=True)
opts = f"fd={fd},rootmode=40000,user_id=0,group_id=0".encode()
r = libc.mount(b"fuseprobe", b"/tmp/fuseprobe", b"fuse", 0, opts)
if r != 0:
    e = ctypes.get_errno(); print("== mount -t fuse: refused:", errno.errorcode.get(e, e), os.strerror(e))
else:
    print("== mount -t fuse: ok")
    libc.umount2(b"/tmp/fuseprobe", 2)
PY
if command -v docker >/dev/null 2>&1; then
    echo "== docker: $(docker version --format '{{.Server.Version}}' 2>&1)"
    img=${FUSE_PROBE_IMAGE:-$(docker inspect --format '{{.Config.Image}}' "$(hostname)" 2>/dev/null)}
    echo "== the image for the container: ${img:-none found}"
    if [ -n "$img" ]; then
        docker run --rm -i --device /dev/fuse --cap-add SYS_ADMIN --network none "$img" sh -s < "$0" 2>&1 |
            sed 's/^/   [container] /'
    fi
else
    echo "== docker: no docker command here"
fi
echo "== probe done"
