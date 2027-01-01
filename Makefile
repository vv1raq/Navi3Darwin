BUILD  := build
INC    := -Icommon -Idriver/core -Idriver/smu -Idriver/gmc -Idriver/dcn -Idriver/native -Iinclude -Igenerated -I.
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pthread

CORE := driver/core/rdna3_core.c driver/core/rdna3_ring.c
DISC := driver/core/rdna3_discovery.c
HDRS := $(wildcard common/*.h driver/*/*.h include/rdna3_regs/*.h generated/gfx11_regs.h)

TESTS := core discovery smu rebar vm vm_matrix vram gmc psp psp_ring fw fw_resources ring ih gfx sdma mes dcn n48n pm4 regs addrlib fuzz_negative fault_recovery imu mec_compute submit_e2e pm vcn rt audio

SRCS_core      := $(CORE)
SRCS_discovery := $(CORE) $(DISC)
SRCS_smu       := $(CORE) $(DISC) driver/smu/rdna3_smu.c
SRCS_rebar     := $(CORE) driver/core/rdna3_rebar.c
SRCS_vm        := driver/gmc/rdna3_vm.c
SRCS_vm_matrix := $(CORE) driver/gmc/rdna3_vm.c
SRCS_addrlib := driver/gmc/rdna3_addrlib.c
SRCS_vram      := driver/gmc/rdna3_vram.c
SRCS_gmc       := $(CORE) $(DISC) driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c
SRCS_psp := $(CORE) $(DISC) driver/gmc/rdna3_vram.c driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_psp_ring := $(SRCS_psp)
SRCS_fw  := $(CORE) $(DISC) driver/gmc/rdna3_vram.c driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_fw_resources := $(CORE) driver/core/rdna3_fw.c
SRCS_ring := $(CORE)
SRCS_ih := $(CORE) $(DISC) driver/core/rdna3_ih.c
SRCS_submit_e2e := $(CORE) $(DISC) driver/core/rdna3_ih.c driver/gmc/rdna3_vm.c
SRCS_gfx := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_gfx.c driver/core/rdna3_gfx_rlc.c driver/core/rdna3_gfx_ring.c driver/smu/rdna3_smu.c
SRCS_imu := $(SRCS_gfx)
SRCS_mec_compute := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_gfx.c driver/core/rdna3_gfx_rlc.c driver/core/rdna3_gfx_ring.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c driver/core/rdna3_mes.c driver/core/rdna3_mes_log.c driver/core/rdna3_mes_computeq.c driver/native/rdna3_n48n.c driver/native/rdna3_n48n_bo.c driver/native/rdna3_n48n_submit.c driver/native/rdna3_n48n_scanout.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/smu/rdna3_smu.c
SRCS_sdma := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_sdma.c
SRCS_mes := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c driver/core/rdna3_mes.c driver/core/rdna3_mes_log.c driver/core/rdna3_mes_computeq.c
SRCS_dcn := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_vram.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/dcn/rdna3_dcn_replay.c driver/dcn/mode_timing.c driver/smu/rdna3_smu.c
SRCS_n48n := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_mes.c driver/core/rdna3_mes_log.c driver/core/rdna3_mes_computeq.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/smu/rdna3_smu.c driver/native/rdna3_n48n.c driver/native/rdna3_n48n_bo.c driver/native/rdna3_n48n_submit.c driver/native/rdna3_n48n_scanout.c

SRCS_fuzz_negative := $(CORE) $(DISC) driver/core/rdna3_fw.c
SRCS_fault_recovery := $(CORE)
SRCS_pm := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_gfx.c driver/core/rdna3_gfx_rlc.c driver/core/rdna3_gfx_ring.c driver/smu/rdna3_smu.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/dcn/rdna3_dcn_replay.c driver/dcn/mode_timing.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c
SRCS_vcn := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_gmc.c driver/core/rdna3_vcn.c driver/core/rdna3_psp.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
SRCS_rt := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_gmc.c driver/core/rdna3_rt.c driver/core/rdna3_psp.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
SRCS_audio := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_gmc.c driver/core/rdna3_audio.c driver/core/rdna3_psp.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
SRCS_hdmi := $(CORE) $(DISC) driver/gmc/rdna3_gmc.c driver/dcn/rdna3_hdmi.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/dcn/rdna3_dcn_replay.c driver/dcn/mode_timing.c driver/core/rdna3_psp.c driver/core/rdna3_ring.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
SRCS_rebar_reloc := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_gmc.c driver/core/rdna3_rebar.c driver/core/rdna3_psp.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
SRCS_hw_cam := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_gmc.c driver/core/rdna3_ih.c driver/core/rdna3_psp.c driver/smu/rdna3_smu.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c
TESTS += dispatch
TESTS += engines
SRCS_engines := $(SRCS_vcn) driver/core/rdna3_rt.c driver/core/rdna3_audio.c
SRCS_pm4 :=
SRCS_regs :=

.PHONY: test test-c test-kext test-rust test-remu test-remu-build test-vulkan-soft test-negative check-kext package repro-build zip clean tools/metallib2gfx11

# Unified test workflow:
#   test-c           C driver tests against the mock HAL/register layer (tests/)
#   test-remu        RDNA3 ISA oracle tests (optional external remu emulator)
#   test-rust        Rust runtime unit/integration tests (`cargo test` + `accel`)
#   test-vulkan-soft MSL -> SPIR-V -> Vulkan compute on lavapipe/SwiftShader
# Optional external tools (remu, lavapipe/SwiftShader) skip with a message
# when unavailable; the core C and Rust layers always run.
test:
	@echo "==> [1/4] C driver tests (mock HAL/registers)"
	@$(MAKE) test-c
	@echo "==> [2/4] remu RDNA3 shader ISA oracle (optional)"
	@$(MAKE) test-remu
	@echo "==> [3/4] Rust runtime tests (unit + accel)"
	@$(MAKE) test-rust
	@echo "==> [4/4] Software Vulkan compute test (lavapipe/SwiftShader, optional)"
	@$(MAKE) test-vulkan-soft

test-c: $(TESTS:%=$(BUILD)/test_%)
	@set -e; for t in $^; do $$t; done

.SECONDEXPANSION:
$(BUILD)/test_dispatch: runtime/metal_plugin/Navi3Dispatch.h
$(BUILD)/test_gmc $(BUILD)/test_engines: tests/mock_gmc.h
$(BUILD)/test_kext_mock: driver/kext/RDNA3Power.h driver/kext/RDNA3Driver_Internal.h
$(BUILD)/test_pm $(BUILD)/test_vcn: tests/mock_dma_alloc.h
$(BUILD)/test_%: tests/test_%.c $$(SRCS_$$*) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) $(INC) $(SRCS_$*) $< -o $@

$(BUILD):
	mkdir -p $@

# Optional remu RDNA3 ISA emulator (https://github.com/Qazalin/remu).
# Cloned and built into the ignored build/ directory; never vendored.
REMU_DIR  := $(BUILD)/remu
REMU_REPO ?= https://github.com/Qazalin/remu.git
ifeq ($(OS),Windows_NT)
REMU_LIB ?= $(REMU_DIR)/target/release/remu.dll
else ifneq ($(filter Darwin,$(shell uname -s 2>/dev/null)),)
REMU_LIB ?= $(REMU_DIR)/target/release/libremu.dylib
else
REMU_LIB ?= $(REMU_DIR)/target/release/libremu.so
endif

test-remu-build: | $(BUILD)
	@if [ -f "$(REMU_LIB)" ]; then \
		echo "remu: using $(REMU_LIB)"; \
	elif [ -f "$(REMU_DIR)/Cargo.toml" ]; then \
		echo "remu: building in $(REMU_DIR)"; \
		if (cd "$(REMU_DIR)" && cargo build --release); then \
			echo "remu: built $(REMU_LIB)"; \
		else \
			echo "SKIP remu: cargo build failed (oracle tests will skip)"; \
		fi; \
	elif command -v git >/dev/null 2>&1 && command -v cargo >/dev/null 2>&1; then \
		echo "remu: cloning $(REMU_REPO) into $(REMU_DIR)"; \
		rm -rf "$(REMU_DIR)"; \
		if git clone --depth 1 "$(REMU_REPO)" "$(REMU_DIR)" && \
		   (cd "$(REMU_DIR)" && cargo build --release); then \
			echo "remu: built $(REMU_LIB)"; \
		else \
			echo "SKIP remu: clone/build failed (oracle tests will skip)"; \
		fi; \
	else \
		echo "SKIP remu: git/cargo not found (oracle tests will skip)"; \
	fi

test-remu: test-remu-build
	cd runtime && REMU_LIB="$(abspath $(REMU_LIB))" cargo test --test remu_oracle -- --nocapture

test-vulkan-soft:
	cd runtime && cargo test --features accel --test vulkan_soft -- --nocapture

test-rust:
	cd runtime && REMU_LIB="$(abspath $(REMU_LIB))" cargo test && REMU_LIB="$(abspath $(REMU_LIB))" cargo test --features accel

# Negative/fuzz-style and fault/recovery C tests (subset of test-c).
test-negative: $(BUILD)/test_fuzz_negative $(BUILD)/test_fault_recovery
	$(BUILD)/test_fuzz_negative
	$(BUILD)/test_fault_recovery

# Reproducible build + tests (records metadata under build/).
repro-build:
	./tools/build-repro.sh

# Verify a built RDNA3Driver.kext (auto-discovers DerivedData unless KEXT= is set).
# Firmware target defaults to Navi 32 (0x747E); override with KEXT_DEVICE=0x744C etc.
check-kext: $(BUILD)/test_fw_resources
	./tools/check-kext-bundle.sh $(if $(KEXT),--kext "$(KEXT)") --device $(or $(KEXT_DEVICE),0x747E)

# macOS packaging (dry-run safe on any host).
package:
	./tools/package-macos.sh --dry-run

# Syntax-check the Objective-C Metal plugin against the macOS SDK.
# This does not link the Rust staticlib and does not require a GPU.
.PHONY: test-metal-plugin
test-metal-plugin:
	@SDK=$$(xcrun --show-sdk-path 2>/dev/null || echo /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk); \
	for f in runtime/metal_plugin/*.m; do \
		echo "cc $$f"; \
		clang -fsyntax-only -fobjc-arc -fmodules -ferror-limit=2 		  -isysroot "$$SDK" -Iruntime/include -Iruntime/metal_plugin 		  -framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics -framework IOSurface -framework AppKit 		  $$f || exit 1; \
	done

zip: | $(BUILD)
	git archive --format=zip --prefix=Navi3Darwin/ -o $(BUILD)/Navi3Darwin.zip HEAD

clean:
	rm -rf $(BUILD)

# Needs a Mesa tree with mesa-patches/ applied (no macOS and no GPU required).
MESA_DIR ?= ../mesa
.PHONY: test-mesa
test-mesa: | $(BUILD)
	$(CC) -std=gnu11 -Wall -Werror -Wno-enum-compare $(INC) -I$(MESA_DIR)/include -I$(MESA_DIR)/src/amd/common/darwin \
	  $(SRCS_n48n) $(MESA_DIR)/src/amd/common/darwin/ac_darwin_kext.c tests/mesa_loopback.c \
	  -o $(BUILD)/mesa_loopback
	$(BUILD)/mesa_loopback



# --- macOS IOKit KEXT (requires Xcode on macOS) ---
KEXT_PROJECT ?= RDNA3Driver.xcodeproj
KEXT_SCHEME  ?= RDNA3Driver
KEXT_CONFIG  ?= Release
KEXT_DERIVED ?= $(BUILD)/DerivedData

.PHONY: kext build-kext
kext: | $(BUILD)
	@test "$$(uname -s)" = "Darwin" || { echo "error: kext build requires macOS (xcodebuild)"; exit 1; }
	command -v xcodebuild >/dev/null 2>&1 || { echo "error: xcodebuild not found (install Xcode / CLT)"; exit 1; }
	xcodebuild -project "$(KEXT_PROJECT)" -scheme "$(KEXT_SCHEME)" -configuration "$(KEXT_CONFIG)" \
		-derivedDataPath "$(KEXT_DERIVED)" \
		CODE_SIGNING_ALLOWED=NO build
	@echo "Built: $(KEXT_DERIVED)/Build/Products/$(KEXT_CONFIG)/RDNA3Driver.kext"

build-kext: kext

.PHONY: pkg installer-pkg
pkg: | $(BUILD)
	@test "$$(uname -s)" = "Darwin" || { echo "error: pkg build requires macOS (pkgbuild)"; exit 1; }
	./tools/make-installer-pkg.sh --kext "$(KEXT_DERIVED)/Build/Products/$(KEXT_CONFIG)/RDNA3Driver.kext" --version "$(or $(VERSION),0.0.1e)"

installer-pkg: pkg

# Build a loadable .metalplugin bundle (macOS).
# Requires: Xcode/clang, Rust staticlib built for the host.
#   cd runtime && cargo build --release --features accel
#   make metal-plugin-bundle
METAL_PLUGIN_NAME := Navi3MetalPlugin
METAL_PLUGIN_DIR  := $(BUILD)/$(METAL_PLUGIN_NAME).metalplugin
METAL_PLUGIN_SRC  := $(wildcard runtime/metal_plugin/*.m)
METAL_PLUGIN_SDK  := $(shell xcrun --show-sdk-path 2>/dev/null || echo /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk)
CARGO_TARGET_DIR := $(shell cd runtime && cargo metadata --format-version 1 --no-deps 2>/dev/null | sed -n 's/.*"target_directory":"\([^"]*\)".*/\1/p')
METAL_PLUGIN_RUSTLIB := $(CARGO_TARGET_DIR)/release/librdna3.a

.PHONY: metal-plugin-bundle
metal-plugin-bundle: $(BUILD)
	@mkdir -p "$(METAL_PLUGIN_DIR)/Contents/MacOS" "$(METAL_PLUGIN_DIR)/Contents/Resources"
	cp runtime/metal_plugin/Info.plist "$(METAL_PLUGIN_DIR)/Contents/Info.plist"
	clang -bundle -fobjc-arc -fmodules -O2 \
		-isysroot "$(METAL_PLUGIN_SDK)" \
		-Iruntime/include -Iruntime/metal_plugin \
		-framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics -framework IOSurface -framework AppKit \
		$(METAL_PLUGIN_SRC) \
		$(METAL_PLUGIN_RUSTLIB) \
		-o "$(METAL_PLUGIN_DIR)/Contents/MacOS/$(METAL_PLUGIN_NAME)"
	@echo "Built $(METAL_PLUGIN_DIR)"

# Convenience alias.
.PHONY: build-metal-plugin
build-metal-plugin: metal-plugin-bundle

# --- KEXT mock (WSL2/Linux C++ compile + lifecycle/ABI tests) ---
KEXT_CXX_SRCS := driver/kext/RDNA3Driver_Internal.cpp driver/kext/RDNA3Driver_IO.cpp driver/kext/RDNA3Accelerator.cpp driver/kext/RDNA3UserClient.cpp driver/kext/RDNA3NativeClient.cpp driver/kext/RDNA3Framebuffer.cpp \
  mocks/xnu/mock_impl.cpp
KEXT_C_SRCS := $(CORE) $(DISC) driver/core/rdna3_psp.c driver/core/rdna3_fw.c driver/core/rdna3_gfx.c driver/core/rdna3_gfx_rlc.c driver/core/rdna3_gfx_ring.c driver/core/rdna3_ih.c driver/core/rdna3_mes.c driver/core/rdna3_mes_log.c driver/core/rdna3_mes_computeq.c driver/core/rdna3_sdma.c driver/core/rdna3_rebar.c driver/gmc/rdna3_gmc.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/dcn/rdna3_dcn.c driver/dcn/rdna3_dcn_dmub.c driver/dcn/rdna3_dcn_sm.c driver/dcn/rdna3_dcn_replay.c driver/dcn/mode_timing.c driver/smu/rdna3_smu.c driver/native/rdna3_n48n.c driver/native/rdna3_n48n_bo.c driver/native/rdna3_n48n_submit.c driver/native/rdna3_n48n_scanout.c
KEXT_C_SRCS += driver/core/rdna3_vcn.c driver/core/rdna3_rt.c driver/core/rdna3_audio.c driver/gmc/rdna3_addrlib.c
KEXT_C_OBJS := $(KEXT_C_SRCS:%.c=$(BUILD)/kext_%.o)

$(BUILD)/kext_%.o: %.c $(HDRS) | $(BUILD)
	@mkdir -p $(dir $@)
	gcc -std=c11 -Wall -Wextra -Werror -pthread -Icommon -Idriver/core -Idriver/smu -Idriver/gmc -Idriver/dcn -Idriver/display -Idriver/compat -Idriver/native -Iinclude -I. -c $< -o $@

$(BUILD)/test_kext_mock: tests/test_kext_mock.cpp $(KEXT_CXX_SRCS) $(KEXT_C_OBJS) $(HDRS) | $(BUILD)
	g++ -std=c++17 -Wall -Wextra -Werror -Wno-overloaded-virtual -Wno-unused-function -Wno-unused-variable -pthread -Imocks/xnu -Icommon -Idriver/core -Idriver/smu -Idriver/gmc -Idriver/dcn -Idriver/display -Idriver/compat -Idriver/native -Idriver/kext -Iinclude -I. $(KEXT_CXX_SRCS) $(KEXT_C_OBJS) tests/test_kext_mock.cpp -o $@

test-kext: $(BUILD)/test_kext_mock
	$(BUILD)/test_kext_mock

# --- Layer 6: GFX11 ISA compiler CLI (WSL2/Linux/macOS) ---
$(BUILD)/metallib2gfx11: $(BUILD)
	cd runtime && cargo build --features accel --bin metallib2gfx11
	cp runtime/target/debug/metallib2gfx11 $@ 2>/dev/null || cp ../Navi3Darwin-cargo-target/debug/metallib2gfx11 $@

tools/metallib2gfx11: $(BUILD)/metallib2gfx11
	@echo "Built $<"
