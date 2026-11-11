# Перенос сетевых компонентов Beam на Rust

Первый этап охватывает Windows x64. Клиент считает завершённые и потерянные
видеокадры в Rust и передаёт результат в существующий канал телеметрии. Сервер
выполняет политику битрейта R13 в Rust. Результат поступает в действующий
контроллер кодировщика. Формат сетевых отчётов и способы подключения сохранены.

Оба компонента используют одну библиотеку без сторонних Cargo-зависимостей.
Клиент MSVC загружает DLL из каталога приложения, сервер MinGW связывается
со статическим архивом. DLL позволяет сохранить параметры защиты клиента
`/guard:cf` и `/guard:ehcont`.
Код наблюдателя кадров не выделяет память. Состояние политики выделяется один
раз на сеанс. C++ освобождает его через функцию Rust при завершении сеанса.

## Сборка

Откройте Developer PowerShell for VS 2022 для x64. Из корня репозитория
в коротком ASCII-пути соберите библиотеку Rust 1.95.0 для клиента и сервера.

```powershell
rustup toolchain install 1.95.0 --profile minimal
rustup target add --toolchain 1.95.0 x86_64-pc-windows-msvc x86_64-pc-windows-gnu
$env:CARGO_TARGET_DIR = 'C:/BeamBuild/rust-target'
cargo +1.95.0 rustc --manifest-path common/rust-network/Cargo.toml --release --locked --target x86_64-pc-windows-msvc --lib --crate-type cdylib -- -C control-flow-guard=yes
cargo +1.95.0 build --manifest-path common/rust-network/Cargo.toml --release --locked --target x86_64-pc-windows-gnu
$env:BEAM_RUST_NETWORK_TARGET_DIR = $env:CARGO_TARGET_DIR
cmd /c client\scripts\beam\build.bat
```

Для сервера укажите тот же каталог Cargo в терминале MSYS2 UCRT64.

```bash
cd server
BEAM_RUST_NETWORK_TARGET_DIR=C:/BeamBuild/rust-target bash scripts/beam/build.sh
```

При прямом вызове CMake передайте
`-DBEAM_RUST_NETWORK_TARGET_DIR=C:/BeamBuild/rust-target`. Пустой параметр
выбирает исходную реализацию. После изменения Rust-кода пересоберите библиотеки
перед повторной сборкой клиента и сервера.

## Проверки

В UCRT64 соберите тесты с тем же модулем CMake, который подключает Rust в сервер.

```bash
cmake -S common/rust-network/tests -B C:/BeamBuild/rust-network-tests -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBEAM_RUST_NETWORK_TARGET_DIR=C:/BeamBuild/rust-target
cmake --build C:/BeamBuild/rust-network-tests
ctest --test-dir C:/BeamBuild/rust-network-tests --output-on-failure
```

Тест сравнивает решения C++ и Rust для одинаковых временных рядов, включая
потери, большие изменения RTT, паузы и повторные подключения. Существующие
серверные тесты проверяют снижение и восстановление битрейта, защиту качества
и реакцию на выход кодировщика за бюджет. Qt-тест
`client/tests/network/feedback_worker.pro` принимает тот же параметр сборки.
Он проверяет счётчики кадров, обмен отчётами и завершение фонового потока.
Для запуска этого теста добавьте каталог с `beam_netcore.dll` в PATH процесса.

Для замера цены вызова библиотеки запустите `rust-network-parity.exe --benchmark`
после окончания сборки. Замер сравнивает только вычисления контроллера и
наблюдателя. На следующем этапе для выбора участков миграции сравнивайте
сеансы при одинаковом кодеке, разрешении, FPS и содержимом. Измеряйте задержку
первого кадра, выбросы времени кадра, восстановление после потерь, CPU и память.
В первую очередь переносите участки, на которых профиль подтверждает расход
ресурсов или где безопасное владение состоянием устраняет конкретный дефект.
