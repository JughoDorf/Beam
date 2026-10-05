#!/usr/bin/env bash
set -euo pipefail
api="${BEAM_TEST_API:-35}"
flavor="${BEAM_TEST_FLAVOR:-default}"
case "$flavor-$api" in
  default-35) image="system-images;android-35;default;x86_64"; report=dist/ui ;;
  default-21) image="system-images;android-21;default;x86_64"; report=dist/ui-api21; export BEAM_TEST_TLS_MODE=legacy ;;
  android-tv-31) image="system-images;android-31;android-tv;x86"; report=dist/ui-tv31 ;;
  *) exit 2 ;;
esac
mkdir -p "$report"
source tests/native-tls-fixture.sh
sudo chmod 666 /dev/kvm
"$ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager" 'platform-tools' 'emulator' "$image" > "$report/sdk.log"
export PATH="$ANDROID_HOME/platform-tools:$PATH"
export ANDROID_USER_HOME="$RUNNER_TEMP/beam-android-$api-$flavor"
export ANDROID_AVD_HOME="$ANDROID_USER_HOME/avd"
mkdir -p "$ANDROID_AVD_HOME"
# TV images carry their own leanback configuration; the phone profile is not applied to TV.
device=()
if [[ "$flavor" == default ]]; then device=(--device pixel_6); fi
printf 'no\n' | "$ANDROID_HOME/cmdline-tools/latest/bin/avdmanager" create avd -n beam-ui -k "$image" "${device[@]}"
test -f "$ANDROID_AVD_HOME/beam-ui.ini"
# The TV image defaults to a multi-gigabyte userdata disk; these isolated checks
# install two small APKs and need only a 1 GB partition on the shared runner.
sed -i '/^disk\.dataPartition\.size=/d' "$ANDROID_AVD_HOME/beam-ui.avd/config.ini"
printf '\ndisk.dataPartition.size=1G\n' >> "$ANDROID_AVD_HOME/beam-ui.avd/config.ini"
adb kill-server
"$ANDROID_HOME/emulator/emulator" -avd beam-ui -no-window -no-audio -no-snapshot -no-boot-anim -gpu swiftshader_indirect -cores 2 -memory 2048 > "$report/emulator.log" 2>&1 &
emulator_pid=$!
cleanup() {
  # Preserve a compositor frame and app thread dump even if the test harness times out.
  timeout 5 adb exec-out screencap -p > "$report/device-screen.png" || true
  app_pid=$(adb shell ps | awk '/io.beam.android.debug$/ {print $2}' | tr -d '\r')
  if [[ "$app_pid" =~ ^[0-9]+$ ]]; then timeout 5 adb shell run-as io.beam.android.debug kill -3 "$app_pid" || true; fi
  timeout 5 adb logcat -d > "$report/logcat.txt" || true
  for name in home-portrait home-landscape session-menu failure; do
    timeout 5 adb exec-out run-as io.beam.android.debug cat "files/beam-ui/$name.png" > "$report/$name.png" || true
  done
  kill "$emulator_pid" || true
  wait "$emulator_pid" || true
  cp "$BEAM_TLS_FIXTURE_DIR/server.log" "$report/openssl-emulator.log" || true
  kill "$BEAM_TLS_FIXTURE_PID" || true
  wait "$BEAM_TLS_FIXTURE_PID" || true
  # Each image/AVD is private to this disposable runner and this check. Free it before
  # installing the next image so phone, legacy and TV checks fit on the same runner.
  "$ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager" --uninstall "$image" >> "$report/sdk.log" 2>&1 || true
  expected_avd="$(realpath "$RUNNER_TEMP")/beam-android-$api-$flavor"
  if [[ "$(realpath -m "$ANDROID_USER_HOME")" == "$expected_avd" ]]; then rm -rf -- "$ANDROID_USER_HOME"; fi
}
trap cleanup EXIT
timeout 240 adb wait-for-device
for attempt in $(seq 1 90); do
  if [[ "$(adb shell getprop sys.boot_completed | tr -d '\r')" == 1 ]]; then break; fi
  sleep 2
done
[[ "$(adb shell getprop sys.boot_completed | tr -d '\r')" == 1 ]]
adb shell getprop ro.build.version.sdk > "$report/api.txt"
grep -q "^$api" "$report/api.txt"
adb shell pm list features > "$report/features.txt"
if [[ "$flavor" == android-tv ]]; then grep -q android.software.leanback "$report/features.txt"; fi
adb shell settings put system screen_off_timeout 1800000
adb shell svc power stayon true
adb shell input keyevent 224
if [[ "$api" != 21 ]]; then adb shell wm dismiss-keyguard; else adb shell input keyevent 82; fi
if [[ "$flavor" == android-tv ]]; then
  adb shell wm size 1280x720
  adb shell wm density 213
elif [[ "$api" != 21 ]]; then
  adb shell wm size 720x1280
  adb shell wm density 320
fi
adb shell settings put global window_animation_scale 0
adb shell settings put global transition_animation_scale 0
adb shell settings put global animator_duration_scale 0
adb logcat -c
adb install -r app/build/outputs/apk/debug/app-universal-debug.apk
adb install -r app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb push "$BEAM_TLS_CERT" /data/local/tmp/beam-openssl-host.pem
adb shell "run-as io.beam.android.debug sh -c 'mkdir -p files && cat /data/local/tmp/beam-openssl-host.pem > files/openssl-host.pem'"
timeout 360 adb shell am instrument -w io.beam.android.debug.test/com.limelight.beam.BeamUiChecks | tee "$report/result.txt"
grep 'PASS: profiles' "$report/result.txt"
for name in home-portrait home-landscape session-menu; do
  adb exec-out run-as io.beam.android.debug cat "files/beam-ui/$name.png" > "$report/$name.png"
done
adb logcat -d > "$report/logcat.txt"
if grep -A 4 'FATAL EXCEPTION' "$report/logcat.txt" | grep 'io.beam.android'; then exit 1; fi
