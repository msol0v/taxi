LWIP ?= ../../vitis_workspace/kr260_platform/psu_cortexa53_0/standalone_domain/bsp/psu_cortexa53_0/libsrc/lwip211_v1_7/src/lwip-2.1.1/src
CC ?= gcc
SOURCES = test_netif.c $(wildcard $(LWIP)/core/*.c) $(wildcard $(LWIP)/core/ipv4/*.c) $(LWIP)/netif/ethernet.c
.PHONY: test clean
test: test_netif
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 ./test_netif
test_netif: $(SOURCES) ../kr260_netif.c ../kr260_netif.h ../kr260_platform.h $(wildcard include/*.h include/arch/*.h)
	$(CC) -std=c11 -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined -Iinclude -I$(LWIP)/include $(SOURCES) -o $@
clean:
	rm -f test_netif
