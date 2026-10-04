#!/usr/bin/env bash
# Source this in the test shell; keep generated private keys outside artifacts.
set -euo pipefail
export BEAM_TLS_FIXTURE_DIR
BEAM_TLS_FIXTURE_DIR=$(mktemp -d "${RUNNER_TEMP:-/tmp}/beam-native-tls.XXXXXX")
openssl req -x509 -newkey rsa:2048 -sha256 -nodes -days 1 \
  -subj '/CN=Beam disposable OpenSSL regression' \
  -keyout "$BEAM_TLS_FIXTURE_DIR/host.key" -out "$BEAM_TLS_FIXTURE_DIR/host.pem" \
  > "$BEAM_TLS_FIXTURE_DIR/certificate.log" 2>&1
g++ -std=c++17 tests/openssl_fixture.cpp -o "$BEAM_TLS_FIXTURE_DIR/server" $(pkg-config --cflags --libs openssl)
export BEAM_TLS_CERT="$BEAM_TLS_FIXTURE_DIR/host.pem"
"$BEAM_TLS_FIXTURE_DIR/server" "$BEAM_TLS_CERT" "$BEAM_TLS_FIXTURE_DIR/host.key" "${BEAM_TEST_TLS_MODE:-modern}" > "$BEAM_TLS_FIXTURE_DIR/server.log" 2>&1 &
export BEAM_TLS_FIXTURE_PID=$!
for attempt in $(seq 1 40); do
  if grep -q '^READY:' "$BEAM_TLS_FIXTURE_DIR/server.log"; then break; fi
  kill -0 "$BEAM_TLS_FIXTURE_PID"
  sleep .1
done
grep '^READY:' "$BEAM_TLS_FIXTURE_DIR/server.log"
