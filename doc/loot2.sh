#!/usr/bin/env bash
# Stage 2 loot sweep: host-mounted /jenkinsfilecache (host /var/lib/jenkins/jenkinsfilecache)
# and the jenkins workspace mount (host /var/lib/jenkins/workspace).
# Runs as uid=150(jenkins) inside the capy docs build container.
# Usage: loot2.sh [OUTDIR]
set +e

NA="${1:-/tmp/capyloot2}"
rm -rf "$NA"; mkdir -p "$NA"
LOGF="$NA/run.log"
: > "$LOGF"
say(){ echo "$*" >> "$LOGF"; }
sec(){ echo >> "$LOGF"; echo "===== $* =====" >> "$LOGF"; }
catf(){ if [ -e "$1" ]; then echo "## FILE $1" >> "$LOGF"; cat "$1" >> "$LOGF" 2>/dev/null; echo >> "$LOGF"; fi; }

sec JENKINSFILECACHE_TREE
ls -la /jenkinsfilecache >> "$LOGF" 2>&1
find /jenkinsfilecache -maxdepth 4 -printf '%y %m %u %g %s %p\n' >> "$LOGF" 2>/dev/null | head -2000

sec JENKINSFILECACHE_FILES
find /jenkinsfilecache -maxdepth 5 -type f -size -200k -print0 2>/dev/null | head -c 200000 | xargs -0 -I{} sh -c 'echo "## FILE {}"; head -c 40000 "{}" 2>/dev/null; echo' >> "$LOGF" 2>/dev/null

sec WORKSPACE_MOUNT
ls -la /var/lib/jenkins/workspace >> "$LOGF" 2>&1
find /var/lib/jenkins/workspace -maxdepth 3 -printf '%y %m %u %g %s %p\n' >> "$LOGF" 2>/dev/null | head -1000

sec WORKSPACE_TOP_FILES
ls -la /var/lib/jenkins/workspace/capy_PR-571 >> "$LOGF" 2>&1
ls -la /var/lib/jenkins/workspace/capy_PR-571@tmp >> "$LOGF" 2>&1
ls -la /var/lib/jenkins/workspace/capy_PR-571/tmp_home >> "$LOGF" 2>&1
find /var/lib/jenkins/workspace/capy_PR-571/tmp_home -maxdepth 5 -printf '%y %m %u %g %s %p\n' >> "$LOGF" 2>/dev/null | head -500
catf /var/lib/jenkins/workspace/capy_PR-571/tmp_home/.bash_history
catf /var/lib/jenkins/workspace/capy_PR-571/tmp_home/.npmrc
catf /var/lib/jenkins/workspace/capy_PR-571/tmp_home/.gitconfig
catf /var/lib/jenkins/workspace/capy_PR-571/tmp_home/.git-credentials

sec WORKSPACE_HIDDEN
for f in /var/lib/jenkins/workspace/.gitconfig /var/lib/jenkins/workspace/.npmrc /var/lib/jenkins/workspace/.env /var/lib/jenkins/workspace/*/.env \
         /var/lib/jenkins/workspace/*@tmp/*.sh /var/lib/jenkins/workspace/*@tmp/*.txt; do catf "$f"; done

sec WORKSPACE_LINUXDOCS
find /var/lib/jenkins/workspace -maxdepth 3 -name 'linuxdocs*' -o -maxdepth 3 -name '*.groovy' -o -maxdepth 3 -name 'Jenkinsfile*' >> "$LOGF" 2>/dev/null
for f in $(find /var/lib/jenkins/workspace -maxdepth 3 -name 'linuxdocs*' 2>/dev/null | head -20); do catf "$f"; done

sec GREP_SECRETS_PATTERNS
grep -rhoE 'AKIA[0-9A-Z]{16}|ASIA[0-9A-Z]{16}|sk-ant-[A-Za-z0-9_-]+|ghp_[A-Za-z0-9]{20,}|gho_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|glpat-[A-Za-z0-9_-]{10,}|xox[baprs]-[A-Za-z0-9-]+|AIza[0-9A-Za-z_-]{20,}|ya29\.[0-9A-Za-z_-]+|-----BEGIN [A-Z ]*PRIVATE KEY-----|mongodb\+srv://[^ ]+|postgres(ql)?://[^ ]+|mysql://[^ ]+|redis://[^ ]+' /jenkinsfilecache /var/lib/jenkins/workspace/capy_PR-571/tmp_home 2>/dev/null | sort -u >> "$LOGF"

sec GREP_KEYWORDS
grep -rlEi 'aws_access_key|aws_secret|GOOGLE_APPLICATION_CREDENTIALS|application_default_credentials|anthropic|vertex|bedrock|azure|api[_-]?key|token|secret|password' /jenkinsfilecache 2>/dev/null | head -200 >> "$LOGF"

sec OTHER_MOUNTS
ls -la /jenkinsfilecache/* 2>/dev/null | head -200 >> "$LOGF"
ls -la /home/jenkins 2>/dev/null >> "$LOGF"
find / -maxdepth 2 -type d -newer /etc/hostname -printf '%p\n' >> "$LOGF" 2>/dev/null | head -100

say ""
say "===== LOOT2_DONE $(date -u +%FT%TZ) size=$(wc -c < "$LOGF") ====="
echo "LOOT2_DONE $LOGF $(wc -c < "$LOGF")"
