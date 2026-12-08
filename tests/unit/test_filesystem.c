#include <stdio.h>
#include <string.h>
#include "filesystem.h"

static int check(int condition, const char *name)
{
    if (!condition) {
        printf("FAIL: %s\n", name);
        return 0;
    }
    printf("PASS: %s\n", name);
    return 1;
}


typedef struct {
    uint8_t data[INFINFS_FILE_MAX];
    size_t size;
} mock_store_t;

static infinfs_status_t mock_put(
    void *context, const void *data, size_t size,
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE])
{
    mock_store_t *store = context;

    if (size > sizeof(store->data))
        return INFINFS_NO_SPACE;

    if (size != 0U)
        memcpy(store->data, data, size);

    store->size = size;
    memset(object_id, 0x5A, INFINFS_OBJECT_ID_SIZE);
    return INFINFS_OK;
}

static infinfs_status_t mock_get(
    void *context, uint64_t lease_id,
    const uint8_t object_id[INFINFS_OBJECT_ID_SIZE],
    void *buffer, size_t capacity, size_t *size)
{
    if (lease_id == 0U) {
        return INFINFS_STORAGE_ERROR;
    }
    mock_store_t *store = context;

    (void)object_id;

    if (size == NULL)
        return INFINFS_INVALID;

    *size = store->size;

    if (capacity < store->size)
        return INFINFS_BUFFER_SMALL;

    if (store->size != 0U && buffer == NULL)
        return INFINFS_INVALID;

    if (store->size != 0U)
        memcpy(buffer, store->data, store->size);

    return INFINFS_OK;
}

static int restored_root_has_home(void)
{
    infinfs_entry_t entries[4];
    size_t count = 0U;

    return infinfs_list("/", entries, 4U, &count) == INFINFS_OK &&
           count == 1U &&
           strcmp(entries[0].name, "home") == 0 &&
           entries[0].type == INFINFS_DIRECTORY;
}

int main(void)
{
    int passed = 1;
    char buffer[128];
    size_t size = 0U;
    size_t count = 0U;
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    uint64_t test_lease_id = 1U;
    infinfs_entry_t entries[8];
    infinfs_restore_node_t snapshot[INFINFS_MAX_NODES];
    mock_store_t store = {0};
    infinfs_storage_backend_t backend = {
        .context = &store,
        .put = mock_put,
        .get = mock_get
    };

    static const char content[] = "Welcome to InfinOS";

    infinfs_set_storage_backend(&backend);
    infinfs_init();

    passed &= check(
        infinfs_mkdir("/home") == INFINFS_OK,
        "create home directory");

    passed &= check(
        infinfs_mkdir("/home/user") == INFINFS_OK,
        "create nested directory");

    passed &= check(
        infinfs_create("/home/user/readme.txt") == INFINFS_OK,
        "create file");

    passed &= check(
        infinfs_create("/home/user/empty.txt") == INFINFS_OK,
        "create empty file");

    memset(object_id, 0xA5, sizeof(object_id));
    size = 99U;

    passed &= check(
        infinfs_lookup("/home/user/empty.txt", object_id, &size) ==
            INFINFS_OK &&
        size == 0U,
        "lookup empty file");

    uint8_t zero_id[INFINFS_OBJECT_ID_SIZE] = {0};

    passed &= check(
        memcmp(object_id, zero_id, sizeof(zero_id)) == 0,
        "empty file has zero object ID");

    passed &= check(
        infinfs_read_authorized(
            "/home/user/empty.txt", 0U, zero_id,
            buffer, sizeof(buffer), &size) == INFINFS_OK &&
        size == 0U,
        "read empty file without object lease");

    passed &= check(
        infinfs_remove("/home/user/empty.txt") == INFINFS_OK,
        "remove empty test file");

    passed &= check(
        infinfs_write("/home/user/readme.txt",
                      content, sizeof(content)) == INFINFS_OK,
        "write file contents");

    passed &= check(
        infinfs_lookup("/home/user/readme.txt", object_id, &size) ==
            INFINFS_OK &&
        size == sizeof(content),
        "lookup file object");

    passed &= check(
        infinfs_read_authorized(
            "/home/user/readme.txt", test_lease_id, object_id,
            buffer, sizeof(buffer), &size) == INFINFS_OK &&
        size == sizeof(content) &&
        memcmp(buffer, content, size) == 0,
        "read file contents with lease");

    passed &= check(
        infinfs_list("/home/user", entries, 8U, &count) ==
            INFINFS_OK &&
        count == 1U &&
        strcmp(entries[0].name, "readme.txt") == 0 &&
        entries[0].type == INFINFS_FILE,
        "list directory entries");

    passed &= check(
        infinfs_rmdir("/home") == INFINFS_NOT_EMPTY,
        "reject removal of non-empty directory");

    passed &= check(
        infinfs_remove("/home/user/readme.txt") == INFINFS_OK,
        "delete file");

    passed &= check(
        infinfs_rmdir("/home/user") == INFINFS_OK &&
        infinfs_rmdir("/home") == INFINFS_OK,
        "remove empty directories");

    passed &= check(
        infinfs_read("/missing", buffer,
                     sizeof(buffer), &size) == INFINFS_NOT_FOUND,
        "reject missing path");


    passed &= check(
        infinfs_mkdir("/home") == INFINFS_OK,
        "prepare edge-case test directory");

    passed &= check(
        infinfs_create("/home") == INFINFS_EXISTS,
        "reject duplicate directory name");

    passed &= check(
        infinfs_create("relative.txt") == INFINFS_INVALID,
        "reject relative paths");

    passed &= check(
        infinfs_rmdir("/") == INFINFS_NOT_FOUND,
        "protect root directory");

    passed &= check(
        infinfs_create("/home/file.txt") == INFINFS_OK &&
        infinfs_create("/home/file.txt/child") != INFINFS_OK,
        "reject traversal through file");

    passed &= check(
        infinfs_create("/home/file.txt") == INFINFS_EXISTS,
        "reject duplicate file");

    passed &= check(
        infinfs_write("/home/file.txt", content,
                      INFINFS_FILE_MAX + 1U) == INFINFS_NO_SPACE,
        "reject oversized file");

    passed &= check(
        infinfs_list("/home", entries, 0U, &count) ==
            INFINFS_BUFFER_SMALL && count > 0U,
        "report insufficient listing capacity");

    passed &= check(
        infinfs_remove("/home/file.txt") == INFINFS_OK &&
        infinfs_create("/home/reused.txt") == INFINFS_OK,
        "reuse deleted node slot");

    passed &= check(
        infinfs_create("/home/abcdefghijklmnopqrstuvwxyz123456") ==
            INFINFS_INVALID,
        "reject overlong filename");

    passed &= check(
        infinfs_mkdir("/home/sub") == INFINFS_OK &&
        infinfs_mkdir("/home/sub/deep") == INFINFS_OK &&
        infinfs_create("/home/sub/deep/item") == INFINFS_OK,
        "create deeply nested paths");

    /* Read-only namespace restoration tests. */
    infinfs_restore_node_t restored[INFINFS_MAX_NODES];
    infinfs_restore_node_t invalid[INFINFS_MAX_NODES];

    memset(restored, 0, sizeof(restored));

    restored[0].state = 1U;
    restored[0].type = INFINFS_DIRECTORY;
    restored[0].parent = 0U;
    restored[0].name[0] = '/';

    restored[1].state = 1U;
    restored[1].type = INFINFS_DIRECTORY;
    restored[1].parent = 0U;
    memcpy(restored[1].name, "home", sizeof("home"));

    restored[2].state = 1U;
    restored[2].type = INFINFS_FILE;
    restored[2].parent = 1U;
    memcpy(restored[2].name, "note", sizeof("note"));
    restored[2].size = sizeof(content);
    memset(restored[2].object_id, 0x5A, INFINFS_OBJECT_ID_SIZE);

    passed &= check(
        infinfs_restore(restored) == INFINFS_OK,
        "restore valid nested namespace");

    passed &= check(
        restored_root_has_home(),
        "restored root directory is accessible");

    passed &= check(
        infinfs_lookup("/home/note", object_id, &size) == INFINFS_OK &&
        size == sizeof(content) &&
        memcmp(object_id, restored[2].object_id,
               INFINFS_OBJECT_ID_SIZE) == 0,
        "restore file metadata and object ID");

    passed &= check(
        infinfs_snapshot(snapshot) == INFINFS_OK,
        "capture namespace snapshot");

    passed &= check(
        snapshot[0].state == 1U &&
        snapshot[1].state == 1U &&
        snapshot[2].state == 1U &&
        snapshot[2].size == sizeof(content) &&
        memcmp(snapshot[2].object_id, restored[2].object_id,
               INFINFS_OBJECT_ID_SIZE) == 0,
        "snapshot preserves directories and file metadata");

    passed &= check(
        infinfs_mkdir("/temporary") == INFINFS_OK &&
        infinfs_restore(snapshot) == INFINFS_OK &&
        infinfs_lookup("/temporary", object_id, &size) ==
            INFINFS_NOT_FOUND &&
        infinfs_lookup("/home/note", object_id, &size) ==
            INFINFS_OK,
        "restore snapshot rolls back namespace mutation");

    passed &= check(
        infinfs_snapshot(NULL) == INFINFS_INVALID,
        "reject null snapshot destination");

    memcpy(invalid, restored, sizeof(invalid));
    invalid[3].state = 1U;
    invalid[3].type = INFINFS_FILE;
    invalid[3].parent = 1U;
    memcpy(invalid[3].name, "note", sizeof("note"));

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject duplicate sibling names");

    passed &= check(
        restored_root_has_home(),
        "failed restore preserves existing namespace");

    memcpy(invalid, restored, sizeof(invalid));
    invalid[3].state = 1U;
    invalid[3].type = INFINFS_FILE;
    invalid[3].parent = 2U;
    memcpy(invalid[3].name, "child", sizeof("child"));

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject file used as parent");

    memcpy(invalid, restored, sizeof(invalid));
    invalid[3].state = 1U;
    invalid[3].type = INFINFS_FILE;
    invalid[3].parent = INFINFS_MAX_NODES;
    memcpy(invalid[3].name, "orphan", sizeof("orphan"));

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject out-of-range parent");

    memset(invalid, 0, sizeof(invalid));
    invalid[0].state = 1U;
    invalid[0].type = INFINFS_DIRECTORY;
    invalid[0].name[0] = '/';

    invalid[1].state = 1U;
    invalid[1].type = INFINFS_DIRECTORY;
    invalid[1].parent = 2U;
    memcpy(invalid[1].name, "first", sizeof("first"));

    invalid[2].state = 1U;
    invalid[2].type = INFINFS_DIRECTORY;
    invalid[2].parent = 1U;
    memcpy(invalid[2].name, "second", sizeof("second"));

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject directory parent cycle");

    memcpy(invalid, restored, sizeof(invalid));
    invalid[3].state = 1U;
    invalid[3].type = INFINFS_FILE;
    invalid[3].parent = 1U;
    memcpy(invalid[3].name, "bad/name", sizeof("bad/name"));

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject path separator in node name");

    memcpy(invalid, restored, sizeof(invalid));
    invalid[3].state = 1U;
    invalid[3].type = INFINFS_FILE;
    invalid[3].parent = 1U;
    memcpy(invalid[3].name, "inconsistent", sizeof("inconsistent"));
    invalid[3].size = 1U;

    passed &= check(
        infinfs_restore(invalid) == INFINFS_INVALID,
        "reject non-empty file without object ID");

    passed &= check(
        restored_root_has_home(),
        "invalid metadata never partially replaces namespace");

    /* Fill every available node, including the final slot. */
    memset(restored, 0, sizeof(restored));
    restored[0].state = 1U;
    restored[0].type = INFINFS_DIRECTORY;
    restored[0].name[0] = '/';

    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        restored[i].state = 1U;
        restored[i].type = INFINFS_FILE;
        restored[i].parent = 0U;
        (void)snprintf(restored[i].name,
                       sizeof(restored[i].name),
                       "f%02u", (unsigned int)i);
    }

    passed &= check(
        infinfs_restore(restored) == INFINFS_OK,
        "restore all 64 node slots");

    {
        infinfs_entry_t all_entries[INFINFS_MAX_NODES - 1U];
        size_t all_count = 0U;
        int found_last = 0;

        infinfs_status_t list_status = infinfs_list(
            "/", all_entries, INFINFS_MAX_NODES - 1U, &all_count);

        for (size_t i = 0U; i < all_count; i++) {
            if (strcmp(all_entries[i].name, "f63") == 0) {
                found_last = 1;
            }
        }

        passed &= check(
            list_status == INFINFS_OK &&
            all_count == INFINFS_MAX_NODES - 1U &&
            found_last,
            "verify final restored node is accessible");
    }

    printf("\\nFilesystem tests: %s\\n",
           passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
