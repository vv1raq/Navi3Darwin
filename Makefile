BUILD  := build
INC    := -Icommon -Idriver/core -Idriver/smu -Idriver/gmc -Idriver/dcn -Idriver/native
CFLAGS := -std=c11 -Wall -Wextra -Werror -pthread $(INC)

CORE := driver/core/rdna3_core.c driver/core/rdna3_ring.c
DISC := driver/core/rdna3_discovery.c
HDRS := $(wildcard common/*.h driver/*/*.h)

TESTS := core discovery smu rebar vm vram gmc psp fw ring ih gfx sdma mes dcn n48n

SRCS_core      := $(CORE)
SRCS_discovery := $(CORE) $(DISC)
SRCS_smu       := $(CORE) $(DISC) driver/smu/rdna3_smu.c
SRCS_rebar     := driver/core/rdna3_rebar.c
SRCS_vm        := driver/gmc/rdna3_vm.c
SRCS_vram      := driver/gmc/rdna3_vram.c
SRCS_gmc       := $(CORE) $(DISC) driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c
SRCS_psp := $(CORE) $(DISC) driver/gmc/rdna3_vram.c driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_fw  := $(CORE) $(DISC) driver/gmc/rdna3_vram.c driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_ring := $(CORE)
SRCS_ih := $(CORE) $(DISC) driver/core/rdna3_ih.c
SRCS_gfx := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_gfx.c
SRCS_sdma := $(CORE) $(DISC) driver/core/rdna3_sdma.c
SRCS_mes := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c driver/core/rdna3_mes.c
SRCS_dcn := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/gmc/rdna3_vram.c driver/dcn/rdna3_dcn.c
SRCS_n48n := $(CORE) $(DISC) driver/gmc/rdna3_vm.c driver/gmc/rdna3_vram.c driver/gmc/rdna3_gmc.c driver/native/rdna3_n48n.c

.PHONY: test test-c test-rust zip clean
test: test-c test-rust

test-c: $(TESTS:%=$(BUILD)/test_%)
	@set -e; for t in $^; do $$t; done

.SECONDEXPANSION:
$(BUILD)/test_%: tests/test_%.c $$(SRCS_$$*) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) $(SRCS_$*) $< -o $@

$(BUILD):
	mkdir -p $@

test-rust:
	cd runtime && cargo test && cargo test --features accel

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



# Build a loadable .metalplugin bundle (macOS).
# Requires: Xcode/clang, Rust staticlib built for the host.
#   cd runtime && cargo build --release --features accel
#   make metal-plugin-bundle
METAL_PLUGIN_NAME := Navi3MetalPlugin
METAL_PLUGIN_DIR  := $(BUILD)/$(METAL_PLUGIN_NAME).metalplugin
METAL_PLUGIN_SRC  := $(wildcard runtime/metal_plugin/*.m)
METAL_PLUGIN_SDK  := $(shell xcrun --show-sdk-path 2>/dev/null || echo /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk)
METAL_PLUGIN_RUSTLIB := runtime/target/release/librdn3_runtime.a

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
