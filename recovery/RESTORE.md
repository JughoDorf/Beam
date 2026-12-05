# Восстановление Beam 2.5.0

Ветка backup/beam-2.5.0-2026-12-05 сохраняет рабочий снимок Windows-клиента, сервера, Android-клиента, Beam Connect, дизайна и скриптов сборки от 5 декабря 2026 года. Предыдущая история Beam остаётся в репозитории Beam. [Репозиторий сайта](https://github.com/JughoDorf/beam-site)

## Исходники и сборка

1. Для скачивания исходников с GitHub аккаунт не нужен.
2. Выполните git clone --branch backup/beam-2.5.0-2026-12-05 --recurse-submodules https://github.com/JughoDorf/Beam.git.
3. Скачайте Beam-Windows-build-dependencies-2026-12-05.zip из выпуска резервной копии и распакуйте в корень клона с сохранением путей client/libs/windows и recovery/artwork. Сверьте SHA256SUMS-public.txt. [Файлы резервной копии](https://github.com/JughoDorf/Beam/releases/tag/backup-2026-12-05)
4. Для Windows установите Visual Studio Build Tools с C++, Windows SDK, Rust 1.95.0 и NSIS. Проверьте проект командами cargo +1.95.0 check --locked --manifest-path rust/Cargo.toml --workspace и cargo +1.95.0 test --locked --manifest-path rust/Cargo.toml --workspace. Перед тестами добавьте client/libs/windows/lib/x64 в PATH. Сервер собирается через CMake по server/scripts/beam/build.sh, общий установщик упаковывается rust/package-windows.ps1.
5. Для Android установите JDK 21, SDK Platform 35, Build Tools 36.0.0, NDK 29.0.14206865 и Rust 1.95.0 с Android-целями. Сборка описана в android-rust/README.md. Для релизной подписи понадобятся файлы из зашифрованного архива.

Текущие выпуски доступны отдельно. [Windows 2.5.0](https://github.com/JughoDorf/beam-site/releases/tag/v2.5.0) · [Android 2.5.0](https://github.com/JughoDorf/beam-site/releases/tag/android-v2.5.0)

## Ключ подписи и настройки Windows

Архив Beam-private-settings-2026-12-05.aesgcm и ключ Beam-Recovery.key хранятся на USB-диске APACER в каталоге Beam-Recovery-2026-12-05. Буква USB-диска после переустановки может измениться.

Запустите recovery/Restore-Private.ps1 в PowerShell 7 с параметрами Archive, RecoveryKey и Destination. Destination должен указывать на новый каталог. Скрипт проверяет целостность архива и извлекает файлы без изменений установленной программы.

- android-signing содержит релизный JKS и параметры подписи. Используйте их по android-rust/README.md. Храните эти файлы вне Git.
- windows/server-config содержит доступные конфиги сервера, учётные записи, состояние сопряжений и сертификат. Переносите их в конфигурацию установленного сервера при остановленной службе.
- windows/client-local содержит сохранённые ПК и настройки Rust-клиента. Восстановите их в %LOCALAPPDATA%/Beam/RustClient после закрытия Beam.
- windows/registry/Beam-client.reg содержит параметры клиента текущего пользователя. Импортируйте после проверки, под той же учётной записью, которой нужен Beam.

## Восстановление прежнего Beam ID

Архив Beam-EasyTier-2026-12-05.aesgcm, если он имеется, содержит исходную папку beam-easytier. Расшифруйте его тем же скриптом Restore-Private.ps1 и ключом Beam-Recovery.key в новый защищённый каталог. Откройте PowerShell от имени администратора.

1. Установите Beam Server и остановите службу BeamServer.
2. Если в C:/Program Files/Beam/Server/config уже есть новая папка beam-easytier, переименуйте её, чтобы сохранить резервную копию. Создайте на её месте пустую папку beam-easytier.
3. Ограничьте доступ к папке для SYSTEM и группы «Администраторы». В PowerShell используйте SID, которые работают на любой локали: `icacls 'C:/Program Files/Beam/Server/config/beam-easytier' /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F'`.
4. Скопируйте из архива файлы profile, reserved-id и enabled, если они присутствуют. Именно profile или reserved-id сохраняет цифры Beam ID. Сохраните прежний порт из sunshine.conf, чтобы формат ID с указанием порта остался прежним. Файлы текущего состояния туннеля Beam создаст заново.
5. Запустите службу BeamServer и сверьте ID на главной странице сервера. После проверки удалите временную расшифрованную копию с диска.

Отключите USB-диск перед форматированием.
