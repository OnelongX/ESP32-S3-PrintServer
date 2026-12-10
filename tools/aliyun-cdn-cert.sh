#!/usr/bin/env bash
# Push the current Let's Encrypt certificate for $DOMAIN to Aliyun CDN.
# Run on the origin server (or from certbot's deploy hook). The aliyun CLI must
# be configured for a RAM user allowed to call cdn:SetCdnDomainSSLCertificate.
#
#   DOMAIN=oneprint.cloud bash tools/aliyun-cdn-cert.sh
set -euo pipefail

DOMAIN="${DOMAIN:-oneprint.cloud}"
LIVE="${LIVE:-/etc/letsencrypt/live/$DOMAIN}"
FULLCHAIN="$LIVE/fullchain.pem"
PRIVKEY="$LIVE/privkey.pem"
CDN_DOMAIN="${CDN_DOMAIN:-$DOMAIN}"

command -v aliyun >/dev/null 2>&1 || { echo "aliyun CLI not found" >&2; exit 1; }
[ -r "$FULLCHAIN" ] || { echo "missing $FULLCHAIN" >&2; exit 1; }
[ -r "$PRIVKEY" ] || { echo "missing $PRIVKEY" >&2; exit 1; }

perm=$(stat -c %a "$PRIVKEY")
if [ "$perm" != "600" ]; then
  echo "privkey permissions are $perm, expected 600" >&2
  exit 1
fi

# The CLI sends the values as arguments; run this on the server only.
aliyun cdn SetCdnDomainSSLCertificate \
  --DomainName "$CDN_DOMAIN" \
  --SSLProtocol on \
  --CertType upload \
  --SSLPub "$(cat "$FULLCHAIN")" \
  --SSLPri "$(cat "$PRIVKEY")" >/dev/null

echo "aliyun-cdn-cert: uploaded $(date -u +%FT%TZ) $CDN_DOMAIN"
