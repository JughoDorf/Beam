# Сборка Beam под Windows x64 и Android

Исходники находятся в `server/`, `client/` и `common/`. Клонируйте весь репозиторий
с подмодулями в ASCII-путь, например `C:\Beam`. Обе части собираются отдельно;
готовые программы упаковываются из каталога сервера.

## Клиент

Нужны Visual Studio 2022 Build Tools с C++ x64, Qt 6.11.2 MSVC2022 x64 и Python.
Скрипт по умолчанию ожидает Qt в `%USERPROFILE%\Qt\6.11.2\msvc2022_64`;
для другого расположения задайте `QTDIR`. Установка Qt описана также в
`client/scripts/beam/fetch-qt.py`.

В свежем клоне скачайте закреплённые публичные библиотеки Moonlight (v17):

```powershell
cd client
powershell -NoProfile -ExecutionPolicy Bypass -File setup-deps.ps1
cmd /c scripts\beam\build.bat
```

`setup-deps.ps1` заменяет содержимое `client/libs/windows`; запускайте его
в свежем клоне или после сохранения собственных изменений зависимостей.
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

## Установщики

После сборки обеих частей и подготовки runtime по разделу ниже, в MSYS2 UCRT64
из каталога `server`:

```bash
EASYTIER_MODULE=/c/Beam/packages/module-stage/easytier bash scripts/beam/package.sh
```

Пакеты создаются в `server/cmake-build-release/`. Скрипт автоматически читает
клиент из `../client/build/deploy-x64-release`; переменная `CLIENT` позволяет
задать другой каталог. Версия сервера берётся из `server/CMakeLists.txt`,
версия клиента — из `client/app/version.txt`. В рабочей ветке сервер — 2.1.4,
Windows-клиент — 2.1.8, дополнительный модуль — 0.1.3. Опубликованные стабильные
версии указаны в README; номера рабочей ветки сами по себе не означают публикацию.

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

Установщик сервера предлагает VPN runtime по выбору; установщик клиента остаётся
отдельным, для него используется пакет модуля. Небольшой helper собирается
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
bash gradlew --no-daemon --max-workers=2 assembleRelease testDebugUnitTest
python3 scripts/package.py
```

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
`dd_configuration_option=disabled`. Сервер 2.0.7 пересобран из этого репозитория
в отдельной копии с ASCII-путём и проверен вместе с клиентом 2.0.6.
Проверки Moonlight и подготовка тестовых настроек описаны в
[MOONLIGHT.md](MOONLIGHT.md). Веб-панель собирается через `npm ci` и
`npm run build`; `node --test tests/web/theme.test.js` проверяет запуск тем.
