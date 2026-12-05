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

int main(void)
{
    int passed = 1;
    char buffer[128];
    size_t size = 0U;
    size_t count = 0U;
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    uint64_t test_lease_id = 1U;
    infinfs_entry_t entries[8];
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

    printf("\nFilesystem tests: %s\n",
           passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
