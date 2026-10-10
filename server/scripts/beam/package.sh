#!/usr/bin/env bash
# Stage and build the independent Beam server and client installers and the combined BeamSetup.
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION="${VERSION:-$(sed -n 's/^project(Beam VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)}"
BUILD=cmake-build-release
CLIENT="${CLIENT:-$(cd .. && pwd)/client/build/deploy-x64-release}"
PYTHON="${PYTHON:-python}"
# The offline server installer always offers EasyTier as an unchecked component.
# Build the verified module-stage with common/easytier/package-runtime.py first.
: "${EASYTIER_MODULE:?Set EASYTIER_MODULE to the verified module-stage/easytier directory}"
EASYTIER_MODULE="$(cygpath -u "$EASYTIER_MODULE")"
"$PYTHON" ../common/easytier/stage-runtime.py --source "$(cygpath -w "$EASYTIER_MODULE")"
STAGE="$(pwd)/$BUILD/beam2-stage"
CLIENT_VERSION="${CLIENT_VERSION:-$(tr -d '\r\n' < "$(dirname "$(dirname "$CLIENT")")/app/version.txt")}"
CLIENT_INSTALLER="$(dirname "$(dirname "$CLIENT")")/scripts/beam/installer/client.nsi"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && "$CLIENT_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
test -f "$BUILD/beam-server.exe"
test -f "$CLIENT/Beam.exe"
test -f "$CLIENT_INSTALLER"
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
# Separate from the mandatory server payload; copied only if the user opts in.
"$PYTHON" ../common/easytier/stage-runtime.py --source "$(cygpath -w "$EASYTIER_MODULE")" --destination "$(cygpath -w "$STAGE/easytier")"
for component in Server Client; do
  lower=$(printf '%s' "$component" | tr '[:upper:]' '[:lower:]')
  component_version="$VERSION"
  installer="scripts/beam/installer/$lower.nsi"
  if [[ "$component" == Client ]]; then component_version="$CLIENT_VERSION"; installer="$CLIENT_INSTALLER"; fi
  OUT="$(pwd)/$BUILD/Beam${component}Setup-$component_version.exe"
  makensis -V2 -INPUTCHARSET UTF8 -DVERSION="$component_version" -DSTAGE="$(cygpath -w "$STAGE")" -DOUTFILE="$(cygpath -w "$OUT")" "$installer"
  echo "INSTALLER OK: $OUT"
done
# One wizard for everything: BeamSetup carries the two installers above, byte for byte, and runs
# them silently with the chosen options, so both stay available and behave the same separately.
BUNDLE_VERSION="${BUNDLE_VERSION:-$(printf '%s\n%s\n' "$VERSION" "$CLIENT_VERSION" | sort -V | tail -1)}"
SETUP="$(pwd)/$BUILD/BeamSetup-$BUNDLE_VERSION.exe"
makensis -V2 -INPUTCHARSET UTF8 -DVERSION="$BUNDLE_VERSION" -DSERVER_VERSION="$VERSION" -DCLIENT_VERSION="$CLIENT_VERSION" \
  -DSERVER_SETUP="$(cygpath -w "$(pwd)/$BUILD/BeamServerSetup-$VERSION.exe")" \
  -DCLIENT_SETUP="$(cygpath -w "$(pwd)/$BUILD/BeamClientSetup-$CLIENT_VERSION.exe")" \
  -DICON="$(cygpath -w "$(pwd)/beam.ico")" -DOUTFILE="$(cygpath -w "$SETUP")" scripts/beam/installer/beam-setup.nsi
echo "INSTALLER OK: $SETUP"
