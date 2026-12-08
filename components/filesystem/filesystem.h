#ifndef INFINOS_FILESYSTEM_H
#define INFINOS_FILESYSTEM_H

#include <stddef.h>
#include <stdint.h>

#define INFINFS_MAX_NODES 64U
#define INFINFS_NAME_MAX 31U
#define INFINFS_PATH_MAX 256U
#define INFINFS_FILE_MAX 4096U
#define INFINFS_OBJECT_ID_SIZE 32U

typedef enum {
    INFINFS_OK = 0,
    INFINFS_INVALID,
    INFINFS_NOT_FOUND,
    INFINFS_EXISTS,
    INFINFS_NOT_DIRECTORY,
    INFINFS_IS_DIRECTORY,
    INFINFS_NO_SPACE,
    INFINFS_NOT_EMPTY,
    INFINFS_BUFFER_SMALL,
    INFINFS_STORAGE_ERROR
} infinfs_status_t;

typedef enum {
    INFINFS_DIRECTORY = 1,
    INFINFS_FILE = 2
} infinfs_type_t;

typedef struct {
    char name[INFINFS_NAME_MAX + 1U];
    infinfs_type_t type;
    size_t size;
} infinfs_entry_t;

typedef struct {
    uint32_t state;
    uint32_t type;
    uint32_t parent;
    char name[INFINFS_NAME_MAX + 1U];
    uint32_t size;
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
} infinfs_restore_node_t;

typedef struct {
    void *context;
    infinfs_status_t (*put)(
        void *context, const void *data, size_t size,
        uint8_t object_id[INFINFS_OBJECT_ID_SIZE]);
    infinfs_status_t (*get)(
        void *context, uint64_t lease_id,
        const uint8_t object_id[INFINFS_OBJECT_ID_SIZE],
        void *buffer, size_t capacity, size_t *size);
} infinfs_storage_backend_t;

void infinfs_set_storage_backend(
    const infinfs_storage_backend_t *backend);

void infinfs_init(void);

infinfs_status_t infinfs_restore(
    const infinfs_restore_node_t nodes[INFINFS_MAX_NODES]);

infinfs_status_t infinfs_snapshot(
    infinfs_restore_node_t nodes[INFINFS_MAX_NODES]);

infinfs_status_t infinfs_mkdir(const char *path);
infinfs_status_t infinfs_create(const char *path);
infinfs_status_t infinfs_write(const char *path,
                               const void *data, size_t size);

infinfs_status_t infinfs_lookup(
    const char *path,
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE],
    size_t *size);

infinfs_status_t infinfs_read_authorized(
    const char *path,
    uint64_t lease_id,
    const uint8_t expected_object_id[INFINFS_OBJECT_ID_SIZE],
    void *buffer, size_t capacity, size_t *size);
infinfs_status_t infinfs_read(const char *path,
                              void *buffer, size_t capacity,
                              size_t *size);
infinfs_status_t infinfs_list(const char *path,
                              infinfs_entry_t *entries,
                              size_t capacity, size_t *count);
infinfs_status_t infinfs_remove(const char *path);
infinfs_status_t infinfs_rmdir(const char *path);

infinfs_status_t infinfs_collect_object_ids(
    uint8_t object_ids[INFINFS_MAX_NODES][INFINFS_OBJECT_ID_SIZE],
    size_t *count);

#endif
