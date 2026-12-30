CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
SOLAROS_FIRMWARE_PROJECT_DIR ?= ../../solar_os
UXN_DIR := ../src
CORE := $(UXN_DIR)/vendor/uxn
CORE_HEADERS := $(CORE)/uxn_core.h $(CORE)/uxn_platform.h
TESTS := uxn_core_test uxn_workspace_test uxn_adapter_test uxn_plumb_target_test uxn_screen_size_test

.PHONY: all test clean

all: $(TESTS)

uxn_core_test: uxn_core_test.c $(CORE_HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(CORE) $< -o $@

uxn_workspace_test: uxn_workspace_test.c $(UXN_DIR)/uxn_workspace.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(UXN_DIR) $< -o $@

uxn_adapter_test: uxn_adapter_test.c $(UXN_DIR)/main.c $(UXN_DIR)/uxn_workspace.h $(CORE_HEADERS) $(wildcard $(SOLAROS_FIRMWARE_PROJECT_DIR)/include/solar_os_*.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) -idirafter "$(SOLAROS_FIRMWARE_PROJECT_DIR)/include" -I$(CORE) $< -o $@

uxn_plumb_target_test: uxn_plumb_target_test.c $(UXN_DIR)/main.c $(UXN_DIR)/uxn_workspace.h $(CORE_HEADERS) $(wildcard $(SOLAROS_FIRMWARE_PROJECT_DIR)/include/solar_os_*.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) -idirafter "$(SOLAROS_FIRMWARE_PROJECT_DIR)/include" -I$(CORE) $< -o $@

uxn_screen_size_test: uxn_screen_size_test.c $(UXN_DIR)/main.c $(UXN_DIR)/uxn_workspace.h $(CORE_HEADERS) $(wildcard $(SOLAROS_FIRMWARE_PROJECT_DIR)/include/solar_os_*.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) -idirafter "$(SOLAROS_FIRMWARE_PROJECT_DIR)/include" -I$(CORE) $< -o $@

test: all
	./uxn_core_test
	./uxn_workspace_test
	./uxn_adapter_test
	./uxn_plumb_target_test
	./uxn_screen_size_test

clean:
	rm -f $(TESTS)
