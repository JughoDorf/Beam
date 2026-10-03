#!/usr/bin/env bash
# Stage and build independent Beam 2.0 server and client installers.
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION="${VERSION:-2.0.8}"
PACKAGE_SUFFIX="${PACKAGE_SUFFIX:-}"
[[ "$PACKAGE_SUFFIX" =~ ^(-compact)?$ ]]
BUILD=cmake-build-release
CLIENT="${CLIENT:-$(cd .. && pwd)/client/build/deploy-x64-release}"
STAGE="$(pwd)/$BUILD/beam2-stage"
CLIENT_VERSION="${CLIENT_VERSION:-$(tr -d '\r\n' < "$(dirname "$(dirname "$CLIENT")")/app/version.txt")}"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && "$CLIENT_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
test -f "$BUILD/beam-server.exe"
test -f "$CLIENT/Beam.exe"
# The stage is a fixed child of this build directory, never an arbitrary path.
case "$STAGE" in "$(pwd)/cmake-build-release/beam2-stage") ;; *) exit 1 ;; esac
rm -rf -- "$STAGE"
cmake --install "$BUILD" --prefix "$STAGE/server" > "$BUILD/codex-install.log"
rm -rf -- "$STAGE/server/scripts"
strip --strip-unneeded "$STAGE/server/beam-server.exe" "$STAGE/server/tools/"*.exe
mkdir -p "$STAGE/client" "$STAGE/sudovda" "$STAGE/vigembus" "$STAGE/server/licenses" "$STAGE/client/licenses"
(cd "$CLIENT" && tar --exclude=./Beam --exclude='./Moonlight Game Streaming Project' --exclude=./cache --exclude=./boxart --exclude='*.log' --exclude=./portable.dat -cf - .) | (cd "$STAGE/client" && tar -xf -)
cp src_assets/windows/drivers/sudovda/{SudoVDA.dll,SudoVDA.inf,sudovda.cat,sudovda.cer,nefconc.exe} "$STAGE/sudovda/"
cp "$BUILD/vigembus_installer.exe" "$STAGE/vigembus/ViGEmBus_Setup_1.21.442.exe"
cp LICENSE "$STAGE/server/licenses/Beam-GPL.txt"
cp NOTICE "$STAGE/server/licenses/NOTICE.txt"
cp src_assets/common/assets/web/public/assets/licenses/THIRD-PARTY-NOTICES.txt "$STAGE/server/licenses/THIRD-PARTY-NOTICES.txt"
cp "$(dirname "$(dirname "$CLIENT")")/LICENSE" "$STAGE/client/licenses/Beam-Moonlight-GPL.txt"
cp beam.ico "$STAGE/beam.ico"
# Prune only the fixed generated stage; never the source deployment or user settings.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$(pwd)/scripts/beam/prune-runtime.ps1")" -StageRoot "$(cygpath -w "$STAGE")"
for component in Server Client; do
  lower=$(printf '%s' "$component" | tr '[:upper:]' '[:lower:]')
  component_version="$VERSION"
  if [[ "$component" == Client ]]; then component_version="$CLIENT_VERSION"; fi
  OUT="$(pwd)/$BUILD/Beam${component}Setup-$component_version$PACKAGE_SUFFIX.exe"
  makensis -V2 -INPUTCHARSET UTF8 -DVERSION="$component_version" -DSTAGE="$(cygpath -w "$STAGE")" -DOUTFILE="$(cygpath -w "$OUT")" "scripts/beam/installer/$lower.nsi"
  echo "INSTALLER OK: $OUT"
done
