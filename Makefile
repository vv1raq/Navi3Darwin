BUILD  := build
INC    := -Icommon -Idriver/core -Idriver/smu -Idriver/gmc -Idriver/dcn
CFLAGS := -std=c11 -Wall -Wextra -Werror $(INC)

CORE := driver/core/rdna3_core.c driver/core/rdna3_ring.c
DISC := driver/core/rdna3_discovery.c
HDRS := $(wildcard common/*.h driver/*/*.h)

TESTS := core discovery smu rebar vm gmc psp fw ring ih gfx mes dcn

SRCS_core      := $(CORE)
SRCS_discovery := $(CORE) $(DISC)
SRCS_smu       := $(CORE) $(DISC) driver/smu/rdna3_smu.c
SRCS_rebar     := driver/core/rdna3_rebar.c
SRCS_vm        := driver/gmc/rdna3_vm.c
SRCS_gmc       := $(CORE) $(DISC) driver/gmc/rdna3_vm.c driver/gmc/rdna3_gmc.c
SRCS_psp := $(CORE) $(DISC) driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_fw  := $(CORE) $(DISC) driver/core/rdna3_psp.c driver/core/rdna3_fw.c
SRCS_ring := $(CORE)
SRCS_ih := $(CORE) $(DISC) driver/core/rdna3_ih.c
SRCS_gfx := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_gfx.c
SRCS_mes := $(CORE) $(DISC) driver/core/rdna3_fw.c driver/core/rdna3_mes.c
SRCS_dcn := $(CORE) $(DISC) driver/dcn/rdna3_dcn.c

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

zip: | $(BUILD)
	git archive --format=zip --prefix=Navi3Darwin/ -o $(BUILD)/Navi3Darwin.zip HEAD

clean:
	rm -rf $(BUILD)
