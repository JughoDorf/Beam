# Beam Android 2.5.0

Нативный Android-клиент для телефона, планшета и телевизора с Android 8+. UI на Kotlin и Jetpack Compose, обнаружение, запросы к серверу и сопряжение в Rust. Один APK включает arm64-v8a, armeabi-v7a и x86_64. У тестовой сборки applicationId `io.beam.android`. Установка поверх прежнего релиза требует его ключа подписи.

## Сборка

Нужны JDK 21, Android SDK Platform 35, Build Tools 36.0.0 и NDK 29.0.14206865. Для сборки OpenSSL понадобятся Perl и GNU Make. Укажите SDK через ANDROID_HOME или `local.properties`. Rust 1.95.0 и cargo-ndk должны быть в PATH.

```sh
rustup toolchain install 1.95.0 --profile minimal --target aarch64-linux-android,armv7-linux-androideabi,x86_64-linux-android
cargo +1.95.0 install cargo-ndk --version 4.1.2 --locked
./gradlew :app:assembleDebug
```

В PowerShell запускайте `./gradlew.bat :app:assembleDebug`. Задача `buildBeamRust` собирает `.so` и передаёт их в Gradle через `app/build/generated/beamRust/jniLibs`. APK появляется в `app/build/outputs/apk/debug/app-debug.apk`.

## Ядро и мост

Windows и Android используют модули `rust/beam-client-core` для mDNS, клиентских HTTPS-запросов, сопряжения по PIN и паролю, списка экранов, превью JPEG, пробуждения ПК, формата буфера обмена, ограничений профилей и записи диагностических отчётов. Сертификаты Android находятся в каталоге `filesDir/rust-client`; резервное копирование отключено в манифесте. Профили Windows и хранилище сертификатов Windows сохраняют существующий формат.

JNI публикует статусы и JPEG независимо. Сетевые вызовы выполняются вне UI-потока.

В A2 используется общий транспорт `beam-media`. На Android его сокеты работают через NDK/POSIX. RTSP, RTP, FEC, контрольный канал, запрос IDR и очередь ввода используют общие реализации с Windows. JNI передаёт закодированные кадры через переиспользуемое представление DirectByteBuffer. Kotlin копирует данные в ограниченные пулы и отдаёт их MediaCodec. Видео выводится напрямую в SurfaceView. Для декодированного Opus используется AudioTrack с режимом низкой задержки.

На главном экране откройте карточку ПК, пройдите вход при необходимости и выберите экран. В сеансе доступны тач или мышь, клавиатура и геймпад, если сервер разрешает ввод. JSON сеансов находится в `filesDir/diagnostics`.

Проверка логики выбора MediaCodec, фолбэка и ограниченных очередей выполняется через `./gradlew :app:testDebugUnitTest`.


## Установка и управление

Пульт ТВ открывает меню сеанса кнопкой Back; с геймпада доступны Start + Select и L1 + R1 + Start. При захвате мыши отпустите левый Ctrl или Alt после нажатия чистой пары. Щелчок по видео снова захватывает мышь. В режиме тачпада один палец двигает курсор, два пальца прокручивают или масштабируют изображение. Настройки кнопки Beam закреплены за профилем.

На поддерживаемых устройствах в меню доступна «Картинка в картинке». Автопереход настраивается отдельно. Синхронизация буфера обмена требует активного сеанса Beam с разрешением сервера. Android читает локальный текст при активном окне. При возврате в сеанс приложение проверяет, не был ли буфер изменён локально, перед применением отложенного ответа.

## Подписанная сборка

Соберите обе версии командой `./gradlew :app:assembleDebug :app:assembleRelease :app:testDebugUnitTest`. Для релизной подписи задайте все четыре переменные `BEAM_ANDROID_KEYSTORE`, `BEAM_ANDROID_STORE_PASSWORD`, `BEAM_ANDROID_KEY_ALIAS` и `BEAM_ANDROID_KEY_PASSWORD`. Альтернативно используйте локальный `android-rust/keystore.properties` с полями `storeFile`, `storePassword`, `keyAlias` и `keyPassword`. При отсутствии параметров Release использует тестовый ключ. Для установки поверх опубликованной версии требуется её ключ подписи. R8 сохраняет имена JNI и колбэков через `app/proguard-rules.pro`.
