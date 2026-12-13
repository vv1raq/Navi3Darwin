# RDNA3Driver — база (этап 1)

AMD RDNA 3 (RX 7000, Navi 31/32/33) на macOS: DriverKit-расширение + user-mode рантайм.

## Структура
| Путь | Язык | Назначение |
|---|---|---|
| `driver/core/` | **C** | Ядро: probe, поиск MMIO BAR, регистры с проверкой границ, таблица DMA. Работает через HAL-колбэки, тестируется на хосте (`make test-c`). |
| `driver/dext/` | C++ (.iig) | Тонкая DriverKit-обвязка: HAL поверх `IOPCIDevice`/`IODMACommand`, `IOUserClient`. DriverKit допускает только C++, поэтому логика вынесена в C-ядро. |
| `runtime/` | **Rust** | Клиент IOKit (FFI), PM4-кодировщик, построитель командных буферов, утилита `rdna3ctl`. `make test-rust`. |
| `common/RDNA3Shared.h` | C | ABI dext ↔ user space (в Rust — `runtime/src/proto.rs`; размер `Info` = 72 байта, проверен тестом). |

## Сборка
1. Xcode → New → Target → DriverKit Driver `RDNA3Driver`.
2. Добавить `driver/core/rdna3_core.{c,h}`, `common/RDNA3Shared.h`, всё из `driver/dext/`; Header Search Paths: `common`, `driver/core`.
3. Подставить `Info.plist` и `.entitlements`; нужен профиль с `com.apple.developer.driverkit.transport.pci` (выдаёт Apple).
4. Хост-приложение с `SystemExtensions` для активации dext. Для разработки: `systemextensionsctl developer on`, ослабленные SIP/AMFI.
5. Рантайм: `cd runtime && cargo build --release` на macOS → `target/release/rdna3ctl` (`info`, `reg <hex>`).

## Проверено / не проверено
- Проверено на Linux: C-ядро (mock-HAL), PM4/cmdbuf/proto на Rust.
- **Не компилировалось**: C++ dext и `device.rs`/`sys.rs` (нужны Xcode + macOS SDK). Сигнатуры PCIDriverKit сверьте с SDK.
- Opcodes PM4 и формат ACQUIRE_MEM/WRITE_DATA взяты по amdgpu/Mesa — сверьте биты с RADV перед отправкой на железо.

## Поправки к исходному описанию
- MMIO у RDNA 3 — BAR5 (VRAM — BAR0, doorbell — BAR2, 2 MB). Эвристика выбирает BAR 128 KB–1 MB, чтобы не принять doorbell за регистры; проверьте по логу.
- DriverKit — user space; KEXT не вариант. PCIe dGPU на Apple Silicon не поддерживается.
- `WriteReg` — только для bring-up, потом убрать.

## Этап 2
PSP + прошивки (по `amdgpu` psp_v13), doorbell BAR2, GMC/IH/RLC/CP, кольца, submit-селектор, RADV-подобный рантайм.

Лог: `log stream --predicate 'eventMessage CONTAINS "RDNA3"'`
