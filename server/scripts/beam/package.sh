#!/usr/bin/env bash
# Stage and build the independent Beam server and client installers and the combined BeamSetup.
set -euo pipefail
cd "$(dirname "$0")/../.."
VERSION="${VERSION:-$(sed -n 's/^project(Beam VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)}"
BUILD=cmake-build-release
SERVER_BUILD="${BEAM_SERVER_BUILD:-$BUILD}"
CLIENT="${CLIENT:-$(cd .. && pwd)/client/build/deploy-x64-release}"
CLIENT_SOURCE="$(cd ../client && pwd)"
CLIENT_DEFINES=()
PRUNE_OPTIONS=()
PYTHON="${PYTHON:-python}"
# The offline server installer always offers EasyTier as an unchecked component.
# Build the verified module-stage with common/easytier/package-runtime.py first.
: "${EASYTIER_MODULE:?Set EASYTIER_MODULE to the verified module-stage/easytier directory}"
EASYTIER_MODULE="$(cygpath -u "$EASYTIER_MODULE")"
"$PYTHON" ../common/easytier/stage-runtime.py --source "$(cygpath -w "$EASYTIER_MODULE")"
STAGE="$(pwd)/$BUILD/beam2-stage"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
test -f "$SERVER_BUILD/beam-server.exe"
if [[ -n "${BEAM_RUST_CLIENT_BUILD:-}" ]]; then
  : "${BEAM_RUST_CLIENT_RUNTIME:?Use the x64 Visual C++ runtime DLL directory}"
  test -f "$BEAM_RUST_CLIENT_BUILD/beam-rust-client.exe"
  # Rust installers include the Rust-enabled server and its Rust service.
  grep -aqF 'Beam Rust host runtime active' "$SERVER_BUILD/beam-server.exe"
  CLIENT_DEFINES+=(-DBEAM_RUST_CLIENT)
  PRUNE_OPTIONS+=(-RustClient)
else
  CLIENT_SOURCE="$(dirname "$(dirname "$CLIENT")")"
  CLIENT_VERSION="${CLIENT_VERSION:-$(tr -d '\r\n' < "$CLIENT_SOURCE/app/version.txt")}"
  [[ "$CLIENT_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
  test -f "$CLIENT/Beam.exe"
fi
CLIENT_INSTALLER="$CLIENT_SOURCE/scripts/beam/installer/client.nsi"
test -f "$CLIENT_INSTALLER"
# The stage is a fixed child of this build directory, never an arbitrary path.
case "$STAGE" in "$(pwd)/cmake-build-release/beam2-stage") ;; *) exit 1 ;; esac
rm -rf -- "$STAGE"
mkdir -p "$BUILD"
cmake --install "$SERVER_BUILD" --prefix "$STAGE/server" > "$BUILD/codex-install.log"
rm -rf -- "$STAGE/server/scripts"
strip --strip-unneeded "$STAGE/server/beam-server.exe" "$STAGE/server/tools/"*.exe
mkdir -p "$STAGE/client" "$STAGE/sudovda" "$STAGE/vigembus" "$STAGE/server/licenses"
if [[ -n "${BEAM_RUST_CLIENT_BUILD:-}" ]]; then
  CLIENT_VERSION="$(powershell.exe -NoProfile -ExecutionPolicy Bypass \
    -File "$(cygpath -w ../rust/stage-client-windows.ps1)" \
    -ClientBuild "$(cygpath -w "$BEAM_RUST_CLIENT_BUILD")" \
    -RuntimeDirectory "$(cygpath -w "$BEAM_RUST_CLIENT_RUNTIME")" \
    -Destination "$(cygpath -w "$STAGE/client")" -Installer)"
  CLIENT_VERSION="${CLIENT_VERSION//$'\r'/}"
else
  (cd "$CLIENT" && tar --exclude=./Beam --exclude='./Moonlight Game Streaming Project' --exclude=./cache --exclude=./boxart --exclude='*.log' --exclude=./portable.dat -cf - .) | (cd "$STAGE/client" && tar -xf -)
fi
[[ "$CLIENT_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
cp src_assets/windows/drivers/sudovda/{SudoVDA.dll,SudoVDA.inf,sudovda.cat,sudovda.cer,nefconc.exe} "$STAGE/sudovda/"
cp "$SERVER_BUILD/vigembus_installer.exe" "$STAGE/vigembus/ViGEmBus_Setup_1.21.442.exe"
cp LICENSE "$STAGE/server/licenses/Beam-GPL.txt"
cp NOTICE "$STAGE/server/licenses/NOTICE.txt"
cp src_assets/common/assets/web/public/assets/licenses/THIRD-PARTY-NOTICES.txt "$STAGE/server/licenses/THIRD-PARTY-NOTICES.txt"
mkdir -p "$STAGE/client/licenses"
cp "$CLIENT_SOURCE/LICENSE" "$STAGE/client/licenses/Beam-Moonlight-GPL.txt"
cp beam.ico "$STAGE/beam.ico"
# Prune only the fixed generated stage; never the source deployment or user settings.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$(pwd)/scripts/beam/prune-runtime.ps1")" -StageRoot "$(cygpath -w "$STAGE")" "${PRUNE_OPTIONS[@]}"
# Separate from the mandatory server payload; copied only if the user opts in.
"$PYTHON" ../common/easytier/stage-runtime.py --source "$(cygpath -w "$EASYTIER_MODULE")" --destination "$(cygpath -w "$STAGE/easytier")"
for component in Server Client; do
  lower=$(printf '%s' "$component" | tr '[:upper:]' '[:lower:]')
  component_version="$VERSION"
  installer="scripts/beam/installer/$lower.nsi"
  component_defines=()
  if [[ "$component" == Client ]]; then
    component_version="$CLIENT_VERSION"
    installer="$CLIENT_INSTALLER"
    component_defines=("${CLIENT_DEFINES[@]}")
  fi
  OUT="$(pwd)/$BUILD/Beam${component}Setup-$component_version.exe"
  makensis -V2 -INPUTCHARSET UTF8 "${component_defines[@]}" -DVERSION="$component_version" -DSTAGE="$(cygpath -w "$STAGE")" -DOUTFILE="$(cygpath -w "$OUT")" "$installer"
  echo "INSTALLER OK: $OUT"
done
USER_CLIENT_SETUP="$(pwd)/$BUILD/BeamClientUserSetup-$CLIENT_VERSION.exe"
makensis -V2 -INPUTCHARSET UTF8 -DBEAM_PER_USER "${CLIENT_DEFINES[@]}" -DVERSION="$CLIENT_VERSION" -DSTAGE="$(cygpath -w "$STAGE")" \
  -DOUTFILE="$(cygpath -w "$USER_CLIENT_SETUP")" "$CLIENT_INSTALLER"
echo "INSTALLER OK: $USER_CLIENT_SETUP"
# One wizard for everything: BeamSetup carries the same two installers, built from the same stage
# without their own copy of the EasyTier module, plus that module once; it runs them silently
# with the chosen options, so both behave exactly as the separate installers above.
INNER="$(pwd)/$BUILD/beam-setup-inner"
case "$INNER" in "$(pwd)/cmake-build-release/beam-setup-inner") ;; *) exit 1 ;; esac
rm -rf -- "$INNER"; mkdir -p "$INNER"
makensis -V2 -INPUTCHARSET UTF8 -DBEAM_EXTERNAL_EASYTIER -DVERSION="$VERSION" -DSTAGE="$(cygpath -w "$STAGE")" \
  -DOUTFILE="$(cygpath -w "$INNER/BeamServerSetup-$VERSION.exe")" scripts/beam/installer/server.nsi
makensis -V2 -INPUTCHARSET UTF8 -DBEAM_EXTERNAL_EASYTIER "${CLIENT_DEFINES[@]}" -DVERSION="$CLIENT_VERSION" -DSTAGE="$(cygpath -w "$STAGE")" \
  -DOUTFILE="$(cygpath -w "$INNER/BeamClientSetup-$CLIENT_VERSION.exe")" "$CLIENT_INSTALLER"
BUNDLE_VERSION="${BUNDLE_VERSION:-$(printf '%s\n%s\n' "$VERSION" "$CLIENT_VERSION" | sort -V | tail -1)}"
SETUP="$(pwd)/$BUILD/BeamSetup-$BUNDLE_VERSION.exe"
CLIENT_SIZE_KB="$(du -sk --apparent-size "$STAGE/client" | cut -f1)"
makensis -V2 -INPUTCHARSET UTF8 -DVERSION="$BUNDLE_VERSION" -DSERVER_VERSION="$VERSION" -DCLIENT_VERSION="$CLIENT_VERSION" \
  -DCLIENT_SIZE_KB="$CLIENT_SIZE_KB" \
  -DSERVER_SETUP="$(cygpath -w "$INNER/BeamServerSetup-$VERSION.exe")" \
  -DCLIENT_SETUP="$(cygpath -w "$INNER/BeamClientSetup-$CLIENT_VERSION.exe")" \
  -DEASYTIER_STAGE="$(cygpath -w "$STAGE/easytier")" \
  -DICON="$(cygpath -w "$(pwd)/beam.ico")" -DOUTFILE="$(cygpath -w "$SETUP")" scripts/beam/installer/beam-setup.nsi
echo "INSTALLER OK: $SETUP"
