# Сборка Beam под Windows x64 и Android

Исходники находятся в `server/` и `client/`. Клонируйте весь репозиторий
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

После сборки обеих частей, в MSYS2 UCRT64 из каталога `server`:

```bash
bash scripts/beam/package.sh
```

Пакеты создаются в `server/cmake-build-release/`. Скрипт автоматически читает
клиент из `../client/build/deploy-x64-release`; переменная `CLIENT` позволяет
задать другой каталог. Версия сервера берётся из `server/CMakeLists.txt`,
версия клиента — из `client/app/version.txt`. В рабочей ветке сервер — 2.0.12,
Windows-клиент — 2.0.8. Опубликованные стабильные версии указаны в README.
Очистка выполняется только в фиксированном временном staging-каталоге.
Клиент можно упаковать отдельно: `python client/scripts/beam/package.py`;
для этого требуется полный репозиторий с общим скриптом очистки в server/.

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
