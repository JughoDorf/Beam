#!/usr/bin/env bash
set -euo pipefail
mkdir -p dist/ui
source tests/native-tls-fixture.sh
sudo chmod 666 /dev/kvm
"$ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager" 'platform-tools' 'emulator' 'system-images;android-35;default;x86_64' > dist/ui/sdk.log
export PATH="$ANDROID_HOME/platform-tools:$PATH"
export ANDROID_USER_HOME="$RUNNER_TEMP/beam-android"
export ANDROID_AVD_HOME="$ANDROID_USER_HOME/avd"
mkdir -p "$ANDROID_AVD_HOME"
printf 'no\n' | "$ANDROID_HOME/cmdline-tools/latest/bin/avdmanager" create avd -n beam-ui -k 'system-images;android-35;default;x86_64' --device pixel_6
test -f "$ANDROID_AVD_HOME/beam-ui.ini"
"$ANDROID_HOME/emulator/emulator" -list-avds
"$ANDROID_HOME/emulator/emulator" -avd beam-ui -no-window -no-audio -no-snapshot -no-boot-anim -gpu swiftshader_indirect -cores 2 -memory 2048 > dist/ui/emulator.log 2>&1 &
emulator_pid=$!
cleanup() {
  timeout 5 adb logcat -d > dist/ui/logcat.txt || true
  for name in home-portrait home-landscape session-menu failure; do
    timeout 5 adb exec-out run-as io.beam.android.debug cat "files/beam-ui/$name.png" > "dist/ui/$name.png" || true
  done
  kill "$emulator_pid" || true
  cp "$BEAM_TLS_FIXTURE_DIR/server.log" dist/ui/openssl-emulator.log || true
  kill "$BEAM_TLS_FIXTURE_PID" || true
}
trap cleanup EXIT
timeout 240 adb wait-for-device
for attempt in $(seq 1 60); do
  if [[ "$(adb shell getprop sys.boot_completed | tr -d '\r')" == 1 ]]; then break; fi
  sleep 2
done
[[ "$(adb shell getprop sys.boot_completed | tr -d '\r')" == 1 ]]
adb shell settings put system screen_off_timeout 1800000
adb shell svc power stayon true
adb shell input keyevent 224
adb shell wm dismiss-keyguard
adb shell wm size 720x1280
adb shell wm density 320
adb shell settings put global window_animation_scale 0
adb shell settings put global transition_animation_scale 0
adb shell settings put global animator_duration_scale 0
adb logcat -c
adb install -r app/build/outputs/apk/debug/app-universal-debug.apk
adb install -r app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb push "$BEAM_TLS_CERT" /data/local/tmp/beam-openssl-host.pem
adb shell "run-as io.beam.android.debug sh -c 'mkdir -p files && cat /data/local/tmp/beam-openssl-host.pem > files/openssl-host.pem'"
timeout 360 adb shell am instrument -w io.beam.android.debug.test/com.limelight.beam.BeamUiChecks | tee dist/ui/result.txt
grep 'PASS: profiles' dist/ui/result.txt
for name in home-portrait home-landscape session-menu; do
  adb exec-out run-as io.beam.android.debug cat "files/beam-ui/$name.png" > "dist/ui/$name.png"
done
adb logcat -d > dist/ui/logcat.txt
if grep -A 4 'FATAL EXCEPTION' dist/ui/logcat.txt | grep 'io.beam.android'; then exit 1; fi
