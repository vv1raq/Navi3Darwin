.PHONY: test test-c test-rust zip
test: test-c test-rust

test-c:
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_core.c driver/core/test_core.c -o /tmp/rdna3_core_test && /tmp/rdna3_core_test
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_core.c driver/core/rdna3_discovery.c driver/core/test_discovery.c \
	   -o /tmp/rdna3_discovery_test && /tmp/rdna3_discovery_test
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_core.c driver/core/rdna3_discovery.c driver/core/rdna3_smu.c driver/core/test_smu.c \
	   -o /tmp/rdna3_smu_test && /tmp/rdna3_smu_test
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_rebar.c driver/core/test_rebar.c -o /tmp/rdna3_rebar_test && /tmp/rdna3_rebar_test
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_vm.c driver/core/test_vm.c -o /tmp/rdna3_vm_test && /tmp/rdna3_vm_test
	cc -std=c11 -Wall -Wextra -Werror -Icommon -Idriver/core \
	   driver/core/rdna3_core.c driver/core/rdna3_discovery.c driver/core/rdna3_vm.c \
	   driver/core/rdna3_gmc.c driver/core/test_gmc.c -o /tmp/rdna3_gmc_test && /tmp/rdna3_gmc_test

test-rust:
	cd runtime && cargo test

zip:
	cd .. && zip -r RDNA3Driver.zip RDNA3Driver -x '*/target/*'
