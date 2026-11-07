BUILD_DIR ?= build
MICROKIT_SDK ?= $(HOME)/opt/microkit/2.4.0
MICROKIT_BOARD ?= qemu_virt_aarch64
MICROKIT_CONFIG ?= debug
LLVM ?= True

BOARD_DIR := $(MICROKIT_SDK)/board/$(MICROKIT_BOARD)/$(MICROKIT_CONFIG)
CC := clang -target aarch64-none-elf
LD := ld.lld

CFLAGS := -c -nostdlib -ffreestanding -g -O2 -Wall -Wextra -Werror \
          -mstrict-align -I$(BOARD_DIR)/include -Iinterfaces
LDFLAGS := -L$(BOARD_DIR)/lib
LIBS := -lmicrokit -Tmicrokit.ld

all: $(BUILD_DIR)/loader.img

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/control.o: components/control/control.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/worker.o: components/worker/worker.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/control.elf: $(BUILD_DIR)/control.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/worker.elf: $(BUILD_DIR)/worker.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/monitor.o: components/monitor/monitor.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/monitor.elf: $(BUILD_DIR)/monitor.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/loader.img: $(BUILD_DIR)/control.elf $(BUILD_DIR)/worker.elf $(BUILD_DIR)/monitor.elf system/infinos.system
	$(MICROKIT_SDK)/bin/microkit system/infinos.system \
		--search-path $(BUILD_DIR) \
		--board $(MICROKIT_BOARD) \
		--config $(MICROKIT_CONFIG) \
		-o $@ -r $(BUILD_DIR)/report.txt

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all clean

HOST_CC := gcc

$(BUILD_DIR)/test_task_validation: tests/unit/test_task_validation.c interfaces/task_validation.h interfaces/task_protocol.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces $< -o $@

test: $(BUILD_DIR)/test_task_validation test-security
	./$(BUILD_DIR)/test_task_validation


test-security:
	python3 tests/security/test_capability_isolation.py

.PHONY: test-security
