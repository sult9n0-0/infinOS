BUILD_DIR ?= build
MICROKIT_SDK ?= $(HOME)/opt/microkit/2.4.0
MICROKIT_BOARD ?= qemu_virt_aarch64
MICROKIT_CONFIG ?= debug
LLVM ?= True

BOARD_DIR := $(MICROKIT_SDK)/board/$(MICROKIT_BOARD)/$(MICROKIT_CONFIG)
CC := clang -target aarch64-none-elf
LD := ld.lld

WAMR_DIR := third_party/wasm-micro-runtime
WAMR_BUILD_DIR := $(WAMR_DIR)/build-infinos
WAMR_ARCHIVE := $(WAMR_BUILD_DIR)/libiwasm.a
PICOLIBC_LIB_DIR ?= /usr/lib/picolibc/aarch64-linux-gnu/lib
LIBGCC ?= /usr/lib/gcc-cross/aarch64-linux-gnu/15/libgcc.a
WAMR_BUILD_JOBS ?= 2

WASM_CC ?= clang
WASM_CFLAGS := --target=wasm32-unknown-unknown -O2 -ffreestanding -nostdlib
WASM_LDFLAGS := -Wl,--no-entry -Wl,--export=run \
                -Wl,--export=run_bad_id_offset \
                -Wl,--allow-undefined \
                -Wl,-z,stack-size=4096 \
                -Wl,--initial-memory=65536 \
                -Wl,--max-memory=65536

WAMR_INCLUDES := -I$(WAMR_DIR)/core/iwasm/include \
                 -I$(WAMR_DIR)/core/shared/platform/include

CFLAGS := -c -nostdlib -ffreestanding -g -O2 -Wall -Wextra -Werror \
          -mstrict-align -I$(BOARD_DIR)/include -Iinterfaces
LDFLAGS := -L$(BOARD_DIR)/lib
LIBS := -lmicrokit -T$(BOARD_DIR)/lib/microkit.ld

all: $(BUILD_DIR)/loader.img

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/control.o: components/control/control.c components/filesystem/filesystem.h interfaces/task_protocol.h interfaces/object_store_protocol.h interfaces/wasm_control_protocol.h interfaces/monitor_protocol.h interfaces/filesystem_protocol.h components/control/console_font.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/task_queue.o: components/worker/task_queue.c interfaces/task_queue.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/task_dag.o: components/worker/task_dag.c interfaces/task_dag.h interfaces/task_queue.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/worker.o: components/worker/worker.c interfaces/task_queue.h interfaces/task_dag.h interfaces/task_result.h interfaces/object_store.h interfaces/task_protocol.h interfaces/task_validation.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/control.elf: $(BUILD_DIR)/control.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/task_result.o: components/worker/task_result.c interfaces/task_result.h interfaces/object_store.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/worker.elf: $(BUILD_DIR)/worker.o $(BUILD_DIR)/task_queue.o $(BUILD_DIR)/task_dag.o $(BUILD_DIR)/task_result.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/object_store_server.o: components/object_store/server.c components/object_store/disk_backend.h interfaces/object_store.h interfaces/object_store_protocol.h interfaces/monitor_protocol.h interfaces/storage_protocol.h interfaces/disk_layout.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/object_store_core.o: components/object_store/object_store_disk_core.c interfaces/object_store.h interfaces/sha256.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/sha256.o: components/object_store/sha256.c interfaces/sha256.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/object_store_disk_backend_v2.o: components/object_store/disk_backend_v2.c components/object_store/disk_backend_v2.h components/object_store/disk_backend.h components/filesystem/disk_format.h interfaces/object_store.h interfaces/disk_layout.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/object_store_disk_backend.o: components/object_store/disk_backend.c components/object_store/disk_backend.h components/filesystem/disk_format.h interfaces/object_store.h interfaces/disk_layout.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/object_store.elf: $(BUILD_DIR)/object_store_server.o $(BUILD_DIR)/object_store_core.o $(BUILD_DIR)/sha256.o $(BUILD_DIR)/object_store_disk_backend.o $(BUILD_DIR)/object_store_disk_backend_v2.o $(BUILD_DIR)/filesystem_disk_format.o $(BUILD_DIR)/filesystem_string.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/storage_server.o: components/storage/server.c components/storage/virtio_blk.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/storage $< -o $@

$(BUILD_DIR)/virtio_blk.o: components/storage/virtio_blk.c components/storage/virtio_blk.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/storage $< -o $@

$(BUILD_DIR)/storage.elf: $(BUILD_DIR)/storage_server.o $(BUILD_DIR)/virtio_blk.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/filesystem_server.o: components/filesystem/server.c components/filesystem/filesystem.h components/filesystem/disk_formatter.h components/filesystem/disk_mount.h interfaces/filesystem_protocol.h interfaces/object_store_protocol.h interfaces/storage_protocol.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_string.o: components/filesystem/string.c components/filesystem/string.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_core.o: components/filesystem/filesystem.c components/filesystem/filesystem.h components/filesystem/string.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_format.o: components/filesystem/disk_format.c components/filesystem/disk_format.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_bitmap.o: components/filesystem/disk_bitmap.c components/filesystem/disk_bitmap.h components/filesystem/disk_format.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_io.o: components/filesystem/disk_io.c components/filesystem/disk_io.h components/filesystem/disk_format.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_formatter.o: components/filesystem/disk_formatter.c components/filesystem/disk_formatter.h components/filesystem/disk_io.h components/filesystem/disk_format.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_mount.o: components/filesystem/disk_mount.c components/filesystem/disk_mount.h components/filesystem/disk_format.h components/filesystem/filesystem.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem_disk_commit.o: components/filesystem/disk_commit.c components/filesystem/disk_commit.h components/filesystem/disk_io.h components/filesystem/filesystem.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -Icomponents/filesystem $< -o $@

$(BUILD_DIR)/filesystem.elf: $(BUILD_DIR)/filesystem_server.o $(BUILD_DIR)/filesystem_core.o $(BUILD_DIR)/filesystem_string.o $(BUILD_DIR)/filesystem_disk_format.o $(BUILD_DIR)/filesystem_disk_bitmap.o $(BUILD_DIR)/filesystem_disk_io.o $(BUILD_DIR)/filesystem_disk_mount.o $(BUILD_DIR)/filesystem_disk_formatter.o $(BUILD_DIR)/filesystem_disk_commit.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(BUILD_DIR)/monitor.o: components/monitor/monitor.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD_DIR)/monitor.elf: $(BUILD_DIR)/monitor.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

$(WAMR_ARCHIVE):
	cmake -S $(WAMR_DIR) -B $(WAMR_BUILD_DIR) \
                -DCMAKE_SYSTEM_NAME=Generic \
                -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
                -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
                -DCMAKE_C_COMPILER=clang \
                -DCMAKE_C_COMPILER_TARGET=aarch64-none-elf \
                -DCMAKE_ASM_COMPILER=clang \
                -DCMAKE_ASM_COMPILER_TARGET=aarch64-none-elf \
                -DCMAKE_C_FLAGS="-ffreestanding -mstrict-align -I$(BOARD_DIR)/include" \
                -DCMAKE_ASM_FLAGS="-mstrict-align" \
                -DWAMR_BUILD_TARGET=AARCH64 \
                -DWAMR_BUILD_PLATFORM=infinos \
                -DWAMR_BUILD_LIBC_BUILTIN=0 \
                -DWAMR_BUILD_LIBC_WASI=0 \
                -DWAMR_BUILD_AOT=0 \
                -DWAMR_BUILD_JIT=0 \
                -DWAMR_BUILD_FAST_JIT=0 \
                -DWAMR_BUILD_LIB_PTHREAD=0 \
                -DWAMR_BUILD_LIB_WASI_THREADS=0 \
                -DWAMR_BUILD_THREAD_MGR=0
	cmake --build $(WAMR_BUILD_DIR) --target vmlib -j$(WAMR_BUILD_JOBS)

$(BUILD_DIR)/guest_module.wasm: components/wasm/test_module.c | $(BUILD_DIR)
	$(WASM_CC) $(WASM_CFLAGS) $(WASM_LDFLAGS) $< -o $@

components/wasm/guest_module.h: $(BUILD_DIR)/guest_module.wasm scripts/embed-wasm.py
	python3 scripts/embed-wasm.py $< $@

$(BUILD_DIR)/wasm.o: components/wasm/wasm.c components/wasm/guest_module.h interfaces/wasm_control_protocol.h $(WAMR_ARCHIVE) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(WAMR_INCLUDES) $< -o $@

$(BUILD_DIR)/wasm.elf: $(BUILD_DIR)/wasm.o $(WAMR_ARCHIVE)
	$(LD) --gc-sections $(LDFLAGS) -L$(PICOLIBC_LIB_DIR) \
		-T$(BOARD_DIR)/lib/microkit.ld \
		$(BUILD_DIR)/wasm.o $(WAMR_ARCHIVE) \
		-lmicrokit -lc -lm $(LIBGCC) -o $@

$(BUILD_DIR)/loader.img: $(BUILD_DIR)/wasm.elf $(BUILD_DIR)/control.elf $(BUILD_DIR)/worker.elf $(BUILD_DIR)/object_store.elf $(BUILD_DIR)/filesystem.elf $(BUILD_DIR)/storage.elf $(BUILD_DIR)/monitor.elf system/infinos.system
	$(MICROKIT_SDK)/bin/microkit system/infinos.system \
		--search-path $(BUILD_DIR) \
		--board $(MICROKIT_BOARD) \
		--config $(MICROKIT_CONFIG) \
		-o $@ -r $(BUILD_DIR)/report.txt

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all clean

HOST_CC := gcc

$(BUILD_DIR)/test_task_result: tests/unit/test_task_result.c components/worker/task_result.c interfaces/task_result.h interfaces/object_store.h interfaces/sha256.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/worker/task_result.c tests/unit/test_task_result.c -o $@

$(BUILD_DIR)/test_task_dag: tests/unit/test_task_dag.c components/worker/task_dag.c interfaces/task_dag.h interfaces/task_queue.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/worker/task_dag.c tests/unit/test_task_dag.c -o $@

$(BUILD_DIR)/test_task_queue: tests/unit/test_task_queue.c components/worker/task_queue.c interfaces/task_queue.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/worker/task_queue.c tests/unit/test_task_queue.c -o $@

$(BUILD_DIR)/test_task_validation: tests/unit/test_task_validation.c interfaces/task_validation.h interfaces/task_protocol.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces $< -o $@

$(BUILD_DIR)/test_sha256: tests/unit/test_sha256.c components/object_store/sha256.c interfaces/sha256.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/object_store/sha256.c tests/unit/test_sha256.c -o $@

$(BUILD_DIR)/test_filesystem: tests/unit/test_filesystem.c components/filesystem/filesystem.c components/filesystem/filesystem.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem $^ -o $@

$(BUILD_DIR)/test_filesystem_disk_format: tests/unit/test_filesystem_disk_format.c components/filesystem/disk_format.c components/filesystem/disk_format.h | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_format.c tests/unit/test_filesystem_disk_format.c -o $@

$(BUILD_DIR)/test_filesystem_disk_bitmap: tests/unit/test_filesystem_disk_bitmap.c components/filesystem/disk_bitmap.c components/filesystem/disk_bitmap.h components/filesystem/disk_format.h | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_bitmap.c tests/unit/test_filesystem_disk_bitmap.c -o $@

$(BUILD_DIR)/test_filesystem_disk_io: tests/unit/test_filesystem_disk_io.c components/filesystem/disk_io.c components/filesystem/disk_io.h components/filesystem/disk_format.h | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_io.c tests/unit/test_filesystem_disk_io.c -o $@

$(BUILD_DIR)/test_filesystem_disk_formatter: tests/unit/test_filesystem_disk_formatter.c components/filesystem/disk_formatter.c components/filesystem/disk_io.c components/filesystem/disk_format.c components/filesystem/disk_mount.c components/filesystem/string.c components/filesystem/filesystem.c | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_format.c components/filesystem/disk_io.c components/filesystem/disk_formatter.c components/filesystem/disk_mount.c components/filesystem/string.c components/filesystem/filesystem.c tests/unit/test_filesystem_disk_formatter.c -o $@

$(BUILD_DIR)/test_filesystem_disk_mount: tests/unit/test_filesystem_disk_mount.c components/filesystem/disk_mount.c components/filesystem/disk_io.c components/filesystem/disk_format.c components/filesystem/filesystem.c components/filesystem/string.c components/filesystem/disk_mount.h | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_format.c components/filesystem/disk_io.c components/filesystem/disk_mount.c components/filesystem/string.c components/filesystem/filesystem.c tests/unit/test_filesystem_disk_mount.c -o $@

$(BUILD_DIR)/test_filesystem_disk_commit: tests/unit/test_filesystem_disk_commit.c components/filesystem/disk_commit.c components/filesystem/disk_mount.c components/filesystem/disk_io.c components/filesystem/disk_format.c components/filesystem/filesystem.c components/filesystem/string.c | $(BUILD_DIR) interfaces/disk_layout.h
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/filesystem components/filesystem/disk_format.c components/filesystem/disk_io.c components/filesystem/disk_mount.c components/filesystem/disk_commit.c components/filesystem/string.c components/filesystem/filesystem.c tests/unit/test_filesystem_disk_commit.c -o $@

$(BUILD_DIR)/test_object_store_disk_backend: tests/unit/test_object_store_disk_backend.c components/object_store/sha256.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c components/object_store/disk_backend_v2.h components/object_store/disk_backend.h components/filesystem/disk_format.c components/filesystem/disk_format.h interfaces/object_store.h interfaces/sha256.h interfaces/disk_layout.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/object_store -Icomponents/filesystem components/filesystem/disk_format.c components/object_store/sha256.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c tests/unit/test_object_store_disk_backend.c -o $@

$(BUILD_DIR)/test_object_store_disk_backend_v2: tests/unit/test_object_store_disk_backend_v2.c components/object_store/object_store.c components/object_store/sha256.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c components/object_store/disk_backend_v2.h components/object_store/disk_backend.h components/filesystem/disk_format.c components/filesystem/disk_format.h interfaces/object_store.h interfaces/sha256.h interfaces/disk_layout.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces -Icomponents/object_store -Icomponents/filesystem components/filesystem/disk_format.c components/object_store/sha256.c components/object_store/object_store.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c tests/unit/test_object_store_disk_backend_v2.c -o $@

$(BUILD_DIR)/test_object_store_disk_core_v2: tests/unit/test_object_store_disk_core_v2.c tests/unit/test_object_store_disk_backend_v2.c components/object_store/object_store_disk_core.c components/object_store/sha256.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c components/filesystem/disk_format.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DINFINOS_OBJECT_STORE_HOST_TEST -Iinterfaces -Icomponents/object_store -Icomponents/filesystem -Itests/unit components/filesystem/disk_format.c components/object_store/sha256.c components/object_store/object_store_disk_core.c components/object_store/disk_backend.c components/object_store/disk_backend_v2.c tests/unit/test_object_store_disk_core_v2.c -o $@

$(BUILD_DIR)/test_object_store: tests/unit/test_object_store.c components/object_store/object_store.c components/object_store/sha256.c interfaces/object_store.h interfaces/sha256.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/object_store/sha256.c components/object_store/object_store.c tests/unit/test_object_store.c -o $@

test: $(BUILD_DIR)/test_filesystem $(BUILD_DIR)/test_filesystem_disk_format $(BUILD_DIR)/test_filesystem_disk_bitmap $(BUILD_DIR)/test_filesystem_disk_io $(BUILD_DIR)/test_filesystem_disk_mount $(BUILD_DIR)/test_filesystem_disk_commit $(BUILD_DIR)/test_filesystem_disk_formatter $(BUILD_DIR)/test_task_result $(BUILD_DIR)/test_task_dag $(BUILD_DIR)/test_task_queue $(BUILD_DIR)/test_task_validation $(BUILD_DIR)/test_sha256 $(BUILD_DIR)/test_object_store $(BUILD_DIR)/test_object_store_disk_backend $(BUILD_DIR)/test_object_store_disk_backend_v2 $(BUILD_DIR)/test_object_store_disk_core_v2 test-security $(BUILD_DIR)/test_cache interfaces/disk_layout.h
	./$(BUILD_DIR)/test_filesystem
	./$(BUILD_DIR)/test_filesystem_disk_format
	./$(BUILD_DIR)/test_filesystem_disk_bitmap
	./$(BUILD_DIR)/test_filesystem_disk_io
	./$(BUILD_DIR)/test_filesystem_disk_mount
	./$(BUILD_DIR)/test_filesystem_disk_commit
	./$(BUILD_DIR)/test_filesystem_disk_formatter
	./$(BUILD_DIR)/test_task_result
	./$(BUILD_DIR)/test_cache
	./$(BUILD_DIR)/test_task_validation
	./$(BUILD_DIR)/test_task_queue
	./$(BUILD_DIR)/test_task_dag
	./$(BUILD_DIR)/test_sha256
	./$(BUILD_DIR)/test_object_store
	./$(BUILD_DIR)/test_object_store_disk_backend
	./$(BUILD_DIR)/test_object_store_disk_backend_v2
	./$(BUILD_DIR)/test_object_store_disk_core_v2


test-security:
	python3 tests/security/test_capability_isolation.py

.PHONY: test-security

$(BUILD_DIR)/test_cache: tests/unit/test_cache.c components/cache/cache.c interfaces/cache.h interfaces/sha256.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinterfaces components/cache/cache.c components/object_store/object_store.c components/object_store/sha256.c tests/unit/test_cache.c -o $@
