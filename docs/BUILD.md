# Сборка Beam под Windows x64 и Android

Исходники находятся в `server/`, `client/` и `common/`. Клонируйте весь репозиторий
с подмодулями в ASCII-путь, например `C:\Beam`. Обе части собираются отдельно;
готовые программы упаковываются из каталога сервера.

В опубликованных архивах соответствующих исходников подмодули уже включены.
Достаточно распаковать архив в короткий ASCII-путь; Git-доступ к закрытому
репозиторию не нужен. Компиляторы, Qt, Android SDK/NDK и закреплённые публичные
библиотеки устанавливаются отдельно по разделам ниже.

## Клиент

Нужны Visual Studio 2022 Build Tools с C++ x64, Qt 6.11.2 MSVC2022 x64 и Python 3.11+.
Скрипт по умолчанию ожидает Qt в `%USERPROFILE%\Qt\6.11.2\msvc2022_64`;
для другого расположения задайте `QTDIR`. Установка Qt описана также в
`client/scripts/beam/fetch-qt.py`.

В свежем клоне скачайте закреплённые публичные библиотеки Moonlight (v17):

```powershell
cd client
powershell -NoProfile -ExecutionPolicy Bypass -File setup-deps.ps1
cmd /c scripts\beam\build.bat
```

`setup-deps.ps1` вызывает `scripts/beam/dependencies.py` через Python 3.11+.
Скрипт использует точные имена v17, проверяет размер и SHA-256 всех архивов,
распаковывает во временный каталог и только затем заменяет `client/libs/windows`.
Ошибка скачивания, проверки или распаковки сохраняет старые библиотеки.
При ошибке замены выполняется откат; если откат невозможен, прежний каталог
сохраняется как `.beam-deps-backup-*` с указанием пути. Успешная замена удаляет
старые зависимости, поэтому собственные изменения библиотек предварительно сохраните.
Результат: `client/build/deploy-x64-release/Beam.exe`.
`BEAM_JOBS` управляет числом заданий сборки (по умолчанию 2).

Издатель в ресурсах и установщиках — Project Beam, названия программ — Beam.
Идентификаторы профилей, служб и путей установки сохраняют имя Beam для обновления
существующих установок. Общая обложка установщиков находится в
`server/scripts/beam/installer/art/`; исходник — `art.html`.
Для изменения обложки выполните `python server/scripts/beam/installer/art/make_art.py`:
нужны Chrome и Windows PowerShell, дополнительные шрифты не требуются.

## Сервер

Нужны MSYS2 UCRT64, CMake, Ninja, GCC, Node.js/npm и NSIS для установщиков.
Пакеты и зависимости перечислены в [server/docs/building.md](../server/docs/building.md)
и `server/cmake/dependencies/`. Скрипт ожидает Node.js в `C:\Program Files\nodejs`.
В терминале **MSYS2 UCRT64** из корня репозитория:

```bash
cd server
bash scripts/beam/build.sh
```

Результат: `server/cmake-build-release/beam-server.exe`.
`BEAM_JOBS` управляет числом заданий (по умолчанию 3).

Параметры экспериментальной сборки Windows с сетевыми компонентами Rust
описаны в [RUST_MIGRATION.md](RUST_MIGRATION.md).

## Установщики

После сборки обеих частей и подготовки runtime по разделу ниже, в MSYS2 UCRT64
из каталога `server`:

```bash
EASYTIER_MODULE=/c/Beam/packages/module-stage/easytier bash scripts/beam/package.sh
```

Пакеты создаются в `server/cmake-build-release/`. Скрипт автоматически читает
клиент из `../client/build/deploy-x64-release`; переменная `CLIENT` позволяет
задать другой каталог. Версия сервера берётся из `server/CMakeLists.txt`,
версия клиента — из `client/app/version.txt`. Windows Server, Windows Client и Android имеют версию 2.3.0;
дополнительный модуль Windows — 0.1.6. Номер исходников сам по себе не означает
публикацию: готовый комплект проверяется отдельно перед обновлением сайта.

Для отдельной упаковки клиента с компонентом ID после подготовки модуля:

```powershell
python client/scripts/beam/package.py --easytier-module C:/Beam/packages/module-stage/easytier
```
Очистка выполняется только в фиксированном временном staging-каталоге.
Установщик сервера содержит EasyTier как необязательный компонент, снятый
при первой установке. `EASYTIER_MODULE` указывает на проверенный каталог
`module-stage/easytier`, полученный через `package-runtime.py`. Скрипт проверяет
состав, версии, manifest и закреплённые SHA-256 перед упаковкой. Без runtime
упаковка прекращается, чтобы не выпускать установщик с отсутствующим пунктом.
`PYTHON` позволяет указать Python 3.11+ для этой проверки.
Клиент можно упаковать отдельно: `python client/scripts/beam/package.py`;
для этого требуется полный репозиторий с общим скриптом очистки в server/.

## Дополнительный модуль EasyTier для Windows

Общий и отдельные Windows-установщики предлагают Beam Connect по выбору.
В общем установщике runtime включён один раз для обоих компонентов. Небольшой helper собирается
вместе с сервером из `common/easytier/host.cpp`; для отдельного MSVC-варианта:

```cmd
cl /nologo /O2 /MT /utf-8 /std:c++17 /EHsc common\easytier\host.cpp /Fe:beam-easytier-host.exe /link bcrypt.lib advapi32.lib shell32.lib iphlpapi.lib
```

Runtime закреплён на EasyTier 2.6.4, Rust 1.95.0 и pnet_datalink 0.35.0.
Для сборки нужны Visual Studio x64 Developer PowerShell, Git, 7-Zip в PATH,
libclang и protoc 29.3 с каталогом include. Подготовьте свежие исходники
EasyTier и pnet_datalink и запустите `common/easytier/build-runtime.ps1`,
передав пути `-EasyTierSource`, `-PnetSource`, `-Protoc`, `-LibClangDirectory`.
Скрипт применяет патч перечисления Windows-адаптеров, ограничивает локальный
RPC чтением сведений об узлах без выдачи конфигурации и (с модуля 0.1.6)
закрепляет один путь данных: UDP раньше TCP, без адресов других VPN и Teredo.
Если `libclang.dll` из MSYS2 не загружается, уберите из PATH `Git\mingw64\bin`:
его старые `libstdc++`/`zlib1` несовместимы. Npcap
не используется. Полученные EXE должны иметь закреплённые в
`runtime_windows.h` SHA-256; при другой сборке сначала проверьте её,
обновите хеши и пересоберите helper, клиент и сервер.

`common/easytier/package-runtime.py` создаёт ZIP и отдельный установщик NSIS.
Он требует проверенные upstream ZIP EasyTier, SDK Wintun, собственные EXE,
helper и тексты лицензий. Параметры перечислены в `--help`. В пакет входят
только перечисленные runtime-файлы, лицензии, инструкция и manifest;
профили, ключи сети и инструменты сборки не включаются. Пользовательская
инструкция и ограничения прототипа: [EASYTIER.md](EASYTIER.md).

## Android

Отдельный нативный клиент находится в `android/`, минимальная версия Android —
5.0 (API 21). Телефоны, планшеты и Android TV используют один проект.
Нужны JDK 21, SDK platform 37.0, build-tools 37.0.0 и NDK 29.0.14206865.
Gradle закреплён wrapper-скриптом. Полные инструкции: [android/README.md](../android/README.md).

```bash
cd android
python3 tests/baseline.py
# Перед сборкой подготовьте libbeam_easytier.so для всех четырёх ABI.
# См. scripts/easytier.py и исходники common/easytier/android-native.
bash gradlew --no-daemon --max-workers=2 assembleRelease testDebugUnitTest
python3 scripts/package.py
```

Gradle сам по себе не гарантирует наличие отдельно собираемого нативного
Beam Connect. `scripts/package.py` проверяет все пять APK до экспорта:
точный набор ABI, `libmoonlight-core.so` и `libbeam_easytier.so`, ELF-архитектуру.
При неполном модуле экспорт прекращается. Для выпуска дополнительно проверяются
ELF-выравнивание 16 КБ для 64-битных библиотек и Connect, подпись и лицензии.
Нативный модуль должен соответствовать закреплённым исходникам и патчам;
его нельзя заменять произвольной библиотекой из интернета.

Универсальный APK содержит четыре ABI; отдельные ARM32/ARM64/x86/x86_64 APK
занимают меньше места. CI собирает release с R8 и удалением лишних ресурсов,
проверяет API 21 и архитектуры. Выходные файлы из CI не подписаны; перед
установкой подпишите их постоянным приватным ключом Beam с поддержкой v1/v2.
Ключ и пароли остаются вне Git/CI. APK приложения не содержит SDK, Gradle,
инструменты подписи или нативные символы отладки.

## Проверки

Без сборки и запуска приложения:

```powershell
python client/tests/network/baseline_transport.py
```

Она проверяет исходные транспортные файлы, FEC/pacing сервера и сохранение
ограничения ввода для клиентов с правами просмотра. Эта же проверка выполняется
в GitHub Actions.

Для дополнительного модуля `common/easytier/test_startup.cpp` проверяет
первоначальные тайм-ауты и отсутствие повторного тайм-аута после готовности
адаптера. Время в тесте задаётся явно: сон/задержка RPC проверяются без ожидания
и без изменения сетевых адаптеров. Сборка: MSVC `/utf-8 /std:c++17 /EHsc`.
`test_runtime_windows.cpp` отдельно проверяет настоящие Windows-файлы и процессы
в собственном временном каталоге. Оба теста включены в GitHub Actions.
`python common/easytier/test_stage_runtime.py` проверяет отказ при повреждении
runtime, подмене закреплённых EXE, лишних приватных файлах и неполных лицензиях.
На Windows с NSIS выполните
`python server/tests/windows/easytier_installer.py --makensis C:/NSIS/makensis.exe`:
он исполняет настоящий необязательный раздел в отдельных временных каталогах
для первой установки, выбора/отказа и обновления. Вызовы брандмауэра записываются
в отчёт, служба, драйверы и системные настройки не меняются.

`common/easytier/test_nodes.cpp` проверяет ограниченный каталог, удаление
дубликатов, резервные адреса, ручные приглашения и отсутствие TUN/NAT/DHCP
в диагностике. Для реальной проверки публичных соединений выполните
`python common/easytier/test_node_probe.py --module C:/Temp/beam-*/module --output C:/Temp/node-results.json`,
заменив путь на отдельную копию проверенного модуля. Скрипт проверяет отказ
одного адреса, асинхронное состояние и завершение при выходе родителя;
он не создаёт виртуальные адаптеры и не использует установленные профили.

В Windows также проверяются `server/tests/windows/tray_notifications.c` и
`tray_unicode.c`: MSVC `/utf-8 /std:c11`, линковка с `shell32.lib user32.lib`,
либо GCC `-std=gnu11 -lshell32 -luser32`. Тесты не регистрируют значок в трее
и не показывают настоящие уведомления. Они проверяют сообщения для Windows,
сохранение уведомления при обновлении статуса и корректную передачу Unicode.

Qt-тесты находятся в `client/tests/network` и `client/tests/overlay`;
unit-тесты сервера — в `server/tests/unit`. Интеграционные скрипты
`server/tests/integration/beam_access.py` и `beam_fps_solo.py` требуют Python,
Pillow, cryptography и **подготовленных отдельных** копий runtime в
`BEAM_TEST_ROOT/server` и `BEAM_TEST_ROOT/client`. Для offscreen используйте
`QTDIR` или положите `qoffscreen.dll` в тестовый `client/platforms`.
Порты тестов — 47000/46995/47001, ввод и mDNS отключены,
`dd_configuration_option=disabled`. Для сетевых испытаний используйте
`client/tests/perf` и отдельные ASCII-каталоги; параметры и версии записываются
в результаты. Измерения не должны идти одновременно с компиляцией.
Проверки Moonlight и подготовка тестовых настроек описаны в
[MOONLIGHT.md](MOONLIGHT.md). Веб-панель собирается через `npm ci` и
`npm run build`; `node --test tests/web/theme.test.js` проверяет запуск тем.

Дополнительные регрессии выпуска 2.3.0:

```powershell
python client/tests/network/dependencies_test.py
python android/tests/package_test.py
```

`server/tests/windows/network_resilience.cpp` проверяет низкий выбранный FPS,
редкие потери после перегрузки, непрерывность подтверждения пробы и её тайм-аут.
Сборка: MSVC `/utf-8 /std:c++20 /EHsc /Iserver` либо GCC `-std=c++20 -Iserver`.
Все эти проверки включены в Source checks.
