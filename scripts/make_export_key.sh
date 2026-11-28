#!/bin/sh
# =============================================================
# make_export_key.sh — regenerate the SE FARX export-signer assets
#
# The Farx Studio IDE signs the APKs it exports on-device with a
# small embedded RSA key pair:
#
#   assets/farx_export_key.pk8   PKCS#8, unencrypted, RSA-2048
#   assets/farx_export_cert.der  X.509 certificate, DER encoded
#
# These two files ship inside the IDE app (they are not secrets —
# this is the demo signing pair). If you lose them, regenerate a
# fresh pair with openssl and re-run the build (scripts/build_41.sh).
# APKs exported with a NEW key cannot install over APKs exported
# with the OLD one — uninstall first.
#
# Requires: openssl
# =============================================================
set -e
OUT=${1:-.}

openssl genrsa -out "$OUT/farx_export_key.pem" 2048
openssl pkcs8 -topk8 -nocrypt -in "$OUT/farx_export_key.pem" -out "$OUT/farx_export_key.pk8"
openssl req -new -x509 -key "$OUT/farx_export_key.pem" -out "$OUT/farx_export_cert.pem" \
  -days 7300 -subj "/CN=Farx Export/O=SE FARX/C=DE"
openssl x509 -in "$OUT/farx_export_cert.pem" -outform DER -out "$OUT/farx_export_cert.der"

rm -f "$OUT/farx_export_key.pem" "$OUT/farx_export_cert.pem"
ls -la "$OUT"/farx_export_key.pk8 "$OUT"/farx_export_cert.der
echo "OK — copy both files into ide/assets/ (or scripts/farx314/assets/)"
