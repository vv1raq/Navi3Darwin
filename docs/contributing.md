# Contributing to Navi3Darwin

Experimental macOS driver for AMD RDNA 3 (Navi 31/32/33) GPUs.

## Prerequisites

- **C tests**: any system with a C compiler (the tests are plain C11, no macOS needed).
- **Rust runtime**: Rust with the stable toolchain (`RUSTUP_TOOLCHAIN=stable cargo test`).
- **DriverKit extension**: Xcode with DriverKit SDK 24.4 (the included `RDNA3Driver.xcodeproj` builds unsigned with `CODE_SIGNING_ALLOWED = NO`; loading it requires a signed provisioning profile).
- **Optional oracles**: [remu](https://github.com/Qazalin/remu) for RDNA3 ISA semantics (built into `build/remu/`) and a software Vulkan ICD (Mesa lavapipe or SwiftShader) for the GPU-less Vulkan compute test. Both skip with a `SKIP` message when unavailable.

The C core has no DriverKit dependencies: it reaches the hardware only through HAL
callbacks, so `make test-c` runs on Linux/WSL.

## Getting started

```bash
git clone https://github.com/vv1raq/Navi3Darwin.git
cd Navi3Darwin
make test        # C tests + remu oracle + Rust tests + software Vulkan test
```

Individual targets:

```bash
make test-c           # host tests of the C code (the TESTS list in the Makefile)
make test-remu        # build/run remu RDNA3 ISA oracle (skips if unavailable)
make test-rust        # cd runtime && cargo test && cargo test --features accel
make test-vulkan-soft # MSL -> SPIR-V -> Vulkan compute on lavapipe/SwiftShader
cd runtime && RUSTUP_TOOLCHAIN=stable cargo test
xcodebuild -project RDNA3Driver.xcodeproj -scheme RDNA3Driver -configuration Debug build
```

The optional layers can be pointed at existing installs with `REMU_LIB=/path/to/libremu.so`
and `NAVI3_SOFTWARE_VK_ICD=/path/to/lvp_icd.json` (or `vk_swiftshader_icd.json`).

## Layout

| Path | Language | Purpose |
|---|---|---|
| `driver/core/` | C | Device probe, BAR lookup, register access, DMA slots, IP discovery, PSP secure-OS boot, firmware parsing, IH, rings, RLC/CP and MES bring-up |
| `driver/smu/` | C | SMU v13 mailbox (read-only probe) |
| `driver/gmc/` | C | Apertures, GART, GPUVM page tables, VMIDs, TLB flush |
| `driver/dcn/` | C | DCN 3.2 boot display readback and scanout move |
| `driver/native/` | C | Kernel half of the RADV Darwin backend (N48N) |
| `driver/dext/` | C++ (.iig) | DriverKit shim: HAL on top of `IOPCIDevice`/`IODMACommand`, plus the `IOUserClient` |
| `common/RDNA3Shared.h` | C | dext <-> user-space ABI, mirrored in `runtime/src/proto.rs` |
| `runtime/` | Rust | IOKit client, PM4 encoder, command-buffer builder, `rdna3ctl` |
| `tests/` | C | Host tests of the C code against mock hardware |
| `tools/` | Python | `gen_gmc_regs.py` regenerates `rdna3_gmc_regs.h` from the Linux headers |
| `RDNA3Driver.xcodeproj/` | Xcode | DriverKit dext target and shared `RDNA3Driver` scheme |

C headers and the shared ABI must stay in sync: the Rust `proto.rs` layout tests
(`gmc_layout_matches_c`, `ip_layouts_match_c`, `psp_layout_matches_c`,
`info_layout_matches_c`, `selectors_match_c`) fail when a struct or selector
number drifts.

## Style

- C: `-std=c11 -Wall -Wextra -Werror`; keep it clean or the build breaks.
- Line endings: LF.
- Commit messages: short, lowercase area prefix, e.g.
  `fw: parse generic firmware images (no SOS)`.

## Adding a test

Add `tests/test_<area>.c` following the existing mock-HAL pattern (see
`tests/test_psp.c`, `tests/test_gmc.c`). Wire it into the `TESTS` list in the
`Makefile`.

Rust integration tests live in `runtime/tests/`: `shader.rs` and `msl_smoke.rs`
cover translation, `remu_oracle.rs` checks RDNA3 ISA semantics on remu, and
`vulkan_soft.rs` runs a compute shader on a software Vulkan ICD.

## Firmware blobs

Firmware blobs are **not** committed. They are read from
[linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) when a
tester needs them; see [docs/DRIVER.md](DRIVER.md#firmware-catalog).

## To Do

## 1) Базовый bring-up KEXT / безопасность / интеграция
- **Жизненный цикл и отказоустойчивость KEXT** (`driver/kext/*`): полный hardening пути probe/start/stop/fail (`Open/Close`, teardown DMA/GART/IH/rings/MES/DCN), обработка частичной инициализации, безопасный recovery после ошибок firmware/CP.
- **Синхронизация**: явная стратегия блокировок/сериализации для IOUserClient-вызовов, interrupt context, ring submit/wait, N48N вызовов (сейчас многое опирается на default dispatch queue; N48N имеет опциональный lock).
- **GPU reset/recovery**: реальный reset-путь (не только локальный teardown), восстановление колец/состояния/клиентов, политика ошибок для in-flight submit.
- **Power management**: обработка sleep/wake, power-gating/clock-gating взаимодействие (особенно с GFXHUB/RLC/SMU/DCN).
- **Логирование/диагностика**: единый уровень логов, rate-limit, дампы ключевых регистров/состояний при fault/reset (CP/IH/GPUVM/DCN/PSP/SMU).
- **Конфигурация bring-up**: безопасные/документированные boot-args/properties (per-feature gating), валидация входных параметров из userspace.

## 2) PCIe / MMIO / BAR / ReBAR
- **Надёжный MMIO/BAR mapping** (`driver/core`, `driver/kext`): финальная проверка выбора BAR (MMIO vs VRAM vs doorbell) на реальном железе, обработка нестандартных раскладок. **[HW]**
- **Resizable BAR (реальная реализация)** (`driver/core/rdna3_rebar.c`, KEXT HAL): сейчас kext callback только подтверждает текущий BAR0 base и не релоцирует BARы; нужен полноценный безопасный relocate/reassign path (или жёсткий/корректный отказ с диагностикой).
- **Doorbell mapping/использование**: стабильный/проверенный BAR2 doorbell path для CP/SDMA/MES/IH RPTR (сейчас MMIO fallback остаётся).

## 3) IP discovery / firmware / PSP / SMU
- **Валидация IP discovery на RDNA3 HW** (`driver/core/rdna3_discovery.c`): подтвердить offsets/VRAM read path/форматы таблиц на Navi 31/32/33, обработать board-specific отклонения. **[HW]**
- **PSP bring-up** (`driver/core/rdna3_psp.c`, `rdna3_fw.c`): подтвердить протокол/регистры/адресацию SOS (`fb_start + offset`), безопасный выбор VRAM scratch-области, ошибки/таймауты/повторы, поддержка всех нужных firmware пакетов.
- **Загрузка не только SOS**: полноценный pipeline для GC/SDMA/VCN/SMU/MES firmware (сейчас загрузка/применение покрывает не весь стек; часть путей bringup-специфична).
- **SMU v13** (`driver/smu/rdna3_smu.c`): подтверждение message IDs/offsets/ответов на HW, расширение read-only запросов при необходимости, защита от гонок mailbox.
- **Каталог firmware** (`rdna3_fw.c`): сверить PCI ID <-> IP/firmware версии по реальным картам, добавить недостающие SKU/варианты, улучшить диагностику несовпадений.

## 4) GMC / VRAM / GPUVM
- **GMC init на HW** (`driver/gmc/rdna3_gmc.c`): подтвердить последовательность gfxhub/mmhub для GC 11.0.0/11.0.2/11.0.3, поведение при powered-off hub, тайминги TLB flush. **[HW]**
- **Безопасный scratch/default page**: убрать/параметризовать рискованное использование VRAM-страницы “64MB ниже конца VRAM” по умолчанию; резервировать через аллокатор/известную safe-region.
- **VRAM allocator** (`driver/gmc/rdna3_vram.c`): полноценные политики размещения (visible/VRAM domain), фрагментация, освобождение/дефрагментация, учёт reserved ranges, лимиты/статистика.
- **GPUVM** (`driver/gmc/rdna3_vm.c`): полный lifecycle VM (create/destroy/resize), защита контекстов/VMID, fault handling hooks, invalidate по диапазонам/VMID, корректная поддержка sparse/PRT на HW.
- **DMA/коэрентность**: явная модель ownership/cache/coherency для page tables/ring/writeback/firmware buffers на целевой платформе.

## 5) GC/CP rings / command submission
- **GC 11 bring-up CP** (`driver/core/rdna3_gfx.c`): довести до рабочего состояния загрузку RLC/PFP/ME/MEC (RS64), старт CP, `CP_RB_ACTIVE`, doorbell/wptr/rptr. **[HW]**
- **RLC/firmware gaps**: реализация clear-state buffer (`RLC_CSIB_*`), v2.4+ extras (tap delays/second RLC и т.п.), корректная последовательность power/clock gating.
- **Ring backend** (`driver/core/rdna3_ring.c`, gfx/sdma emit): надёжный submit/wrap/fence/writeback, backpressure, timeout/recovery, проверка размеров/выравнивания пакетов.
- **SDMA** (`driver/core/rdna3_sdma.c`): полноценная инициализация/очереди/doorbell/fence/IRQ path (сейчас поддержка частичная, в N48N в основном SDMA0 путь).
- **Compute queues (MEC)**: запуск MEC pipes/queues (сейчас MEC оставлен halted), контексты/дескрипторы очередей, синхронизация.
- **PM4/packet layer (runtime)** (`runtime/src/pm4.rs`, `cmdbuf.rs`): расширение набора пакетов для реального рендера/compute (сейчас базовый набор), валидация, поддержка нужных sync/fence/indirect сценариев.

## 6) MES
- **MES HW bring-up** (`driver/core/rdna3_mes.c`): подтверждение регистров/последовательности на реальном GC 11.x, обработка ошибок boot/submission. **[HW]**
- **KIQ/pipe1 API**: отдельный путь отправки пакетов через KIQ ring (сейчас KIQ boot есть, submission API нет).
- **SET_HW_RESOURCES_1 gating**: корректный gate по версии firmware/возможностям, а не только timeout/ошибка submit.
- **Логи MES**: interrupt-driven/async чтение и парсинг логов (сейчас только buffer alloc/program/readback).
- **Queue lifecycle**: полноценный userspace-facing lifecycle (create/map/unmap/destroy/suspend/resume) с привязкой к процессу/VMID; интеграция в N48N/IOUserClient.
- **Безопасность очередей**: ownership/pasid/vmid enforcement, очистка ресурсов при закрытии клиента/процесса.

## 7) Прерывания (IH)
- **Доведение IH на HW** (`driver/core/rdna3_ih.c`, `driver/kext/*`): проверка MSI/MSI-X, ring0/ring1, overflow/retry поведения на реальных картах. **[HW]**
- **Retry CAM / page fault replay**: полноценная программная обработка retry CAM (сейчас только минимальный ack/clear).
- **MMHUB fault status**: чтение/очистка MMHUB L2 fault-status (сейчас GFXHUB покрыт лучше).
- **Doorbell RPTR mode**: полноценная поддержка doorbell RPTR при валидном BAR2 mapping (безопасный fallback на MMIO).
- **Recovery по источникам**: queue-specific recovery для SDMA/MES/CP (сейчас в основном counting/dispatch).
- **Userspace notify/wakeup API**: стабильный контракт событий (EOP/fault/reset) и backpressure при flood.

## 8) Display / DCN 3.2 / WSI
- **Полноценный DCN cold bring-up** (`driver/dcn/*`): DIO/PHY/MPC/DMUB messaging, HDMI/DP PHY programming, clocks/power gating, корректный modeset на реальном оборудовании. **[HW]**
- **Атомарность scanout/modeset**: vblank-synced flip, устранение tearing, robust page-flip state machine, обработка ошибок/таймаутов.
- **Вывод/подключения**: hotplug/HPD IRQ (не только polling), multi-output routing, MST (если нужно), EDID overrides/quirks.
- **Cursor/planes/formats**: курсор, дополнительные plane, форматные преобразования/tiling/DCC пути (где применимо).
- **Интеграция с userspace scanout**: связать N48N/Metal/Vulkan present path с реальным DCN программированием (сейчас scanout/WSI в N48N во многом software-tracked/unsupported).

## 9) N48N / RADV backend (kernel + ABI)
- **Нереализованные селекторы ABI** (`driver/native/rdna3_n48n.c`, контракт в `navi48_native_abi.h`): реализовать недостающие selectors (в коде есть `unsupported_selector()` для не покрытых путей; scanout/DAL/mode/metal-nub/instance-2 scanout и др. сейчас не поддержаны).
- **Submit routing/packets**: добавить VCN packet wrapping/поддержку очередей (сейчас VCN queue IDs валидируются, но wrapping не реализован), расширить SDMA/compute coverage.
- **Синхронизация/ожидание**: полноценные seq/fence/wait semantics, таймауты, отмена, корректная привязка к ring/engine.
- **Host import/BO lifecycle** (`BoImportHost`): довести ownership/lifecycle/limits/edge-cases, поддержка разрозненных страниц и ошибок pin/unpin.
- **Scanout selectors (9..14, 22..26 и др. по ABI)**: реальная реализация acquire/register/present/status/release/instance-2 path (сейчас заглушки/не поддержано в portable core).
- **Mode/Metal nub/accel selectors (15..20 и др.)**: реализовать или формально ограничить согласно выбранному продуктому пути; синхронизировать ABI minor/feature flags.
- **Права/роли клиентов**: модель APP/privileged client (если требуется ABI-совместимость), ограничения по селекторам, аудит доступа.
- **Mesa/RADV интеграция**: закончить и отладить совместимость с патчами (`mesa-patches/*`), обеспечить рабочий userspace stack на macOS. **[HW]**

## 10) User-mode runtime (Rust) / IOUserClient API
- **IOKit client на macOS** (`runtime/src/sys.rs`, `device.rs`): проверить/доделать реальный interop (connect/map/memory types/async notifications), обработку ошибок/таймаутов.
- **Протокол/ABI эволюция** (`common/RDNA3Shared.h`, `runtime/src/proto.rs`): версионирование, строгая валидация размеров/полей, обратная совместимость.
- **Команды управления** (`rdna3ctl`): команды для диагностики/bring-up сценариев (wait/fence/reset/dump/queue stats), безопасные дефолты.
- **Трассировка/дампы**: запись PM4/submit/firmware metadata для отладки на HW.

## 11) Shader pipeline (MSL/AIR -> SPIR-V) и graphics bridge
- **MSL compiler** (`runtime/src/shader/msl.rs`): закрыть пробелы до практически нужного Metal subset (полнота типов/stdlib/атрибутов, control-flow кейсы, edge-cases), улучшить диагностику.
- **AIR/LLVM IR translator** (`runtime/src/shader/air.rs`, `ir.rs`, `emit.rs`): выйти за минимальный subset (stage I/O, textures/samplers/images, atomics/barriers, builtins, threadgroup, argument buffers/metadata и т.д.) или явно ограничить поддерживаемый контракт.
- **Binary metallib path** (`runtime/src/metal/mod.rs`): надёжная загрузка Apple metallib/AIR (сейчас best-effort extraction; много форматов отвергается).
- **Vulkan/MoltenVK/RADV path** (`runtime/src/vulkan.rs`, `runtime/src/metal/*`): end-to-end execution на реальном стеке, feature negotiation, форматы, sync, ошибки драйвера.
- **Argument buffers / descriptors**: полноценная поддержка Metal argument buffer ABI / descriptor indexing (сейчас Tier 2 materialization).
- **Indirect command buffers**: расширение поддержки ICB/indirect features до нужного уровня (сейчас ограниченно, CPU-side encoding + Vulkan indirect execution).
- **WSI/present**: стабильный zero-copy IOSurface import/present (когда доступно), fallback-пути, синхронизация с display.
- **Неподдерживаемые функции**: RT/mesh/tile — либо реализовать через доступные Vulkan extensions (и включить feature gating), либо оставить как корректно неподдержанные с единым API-контрактом.

## 12) Тесты, CI, валидация, релиз
- **HW validation matrix** (код + тест-планы): smoke/bring-up тесты для Navi 31/32/33 (PSP, GMC, SMU, ring, IH, DCN, N48N submit/present).
- **Автотесты**: расширить C mock-тесты на fault/recovery/race cases; Rust tests для ABI/submit/shader edge-cases; интеграционные тесты runtime<->kext на macOS.
- **Fuzz/negative tests**: парсеры firmware/IP-discovery/ABI/command packets/IB/host import.
- **Сборка/упаковка**: воспроизводимая сборка KEXT + runtime + metal plugin bundle, подпись/notarization/установка (dev/prod профили), скрипты деплоя.
- **Документация по фактической поддержке**: матрица поддерживаемых GPU/фич/ограничений, обновлять при каждом реализованном кодовом шаге.


## Documentation

- [docs/DRIVER.md](DRIVER.md) — architecture, register/protocol notes, bring-up order.
- [docs/security.md](security.md) — scope and safety rules for this driver.

## Hardware bring-up

The driver only initializes hardware when the `RDNA3Bringup` property in
`driver/dext/Info.plist` is set. Report issues with the card model/PCI ID, macOS
version, and `rdna3ctl` output.
