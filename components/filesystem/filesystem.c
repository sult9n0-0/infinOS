#include "filesystem.h"

#include "string.h"

typedef struct {
    char name[INFINFS_NAME_MAX + 1U];
    uint32_t parent;
    infinfs_type_t type;
    size_t size;
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    int has_object;
    int used;
} infinfs_node_t;

static infinfs_node_t nodes[INFINFS_MAX_NODES];
static const infinfs_storage_backend_t *storage_backend;

void infinfs_set_storage_backend(
    const infinfs_storage_backend_t *backend)
{
    storage_backend = backend;
}

static int find_child(uint32_t parent, const char *name)
{
    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        if (nodes[i].used &&
            nodes[i].parent == parent &&
            strcmp(nodes[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int resolve(const char *path)
{
    if (path == NULL || path[0] != '/') {
        return -1;
    }

    uint32_t current = 0U;
    const char *p = path;

    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        char name[INFINFS_NAME_MAX + 1U];
        size_t n = 0U;

        while (*p != '\0' && *p != '/') {
            if (n >= INFINFS_NAME_MAX) {
                return -1;
            }
            name[n++] = *p++;
        }
        name[n] = '\0';

        if (strcmp(name, ".") == 0) {
            continue;
        }

        if (strcmp(name, "..") == 0) {
            current = nodes[current].parent;
            continue;
        }

        if (nodes[current].type != INFINFS_DIRECTORY) {
            return -1;
        }

        int child = find_child(current, name);
        if (child < 0) {
            return -1;
        }
        current = (uint32_t)child;
    }

    return (int)current;
}

static infinfs_status_t resolve_parent(
    const char *path, uint32_t *parent, char *name)
{
    if (path == NULL || parent == NULL || name == NULL ||
        path[0] != '/') {
        return INFINFS_INVALID;
    }

    size_t length = strlen(path);
    if (length == 0U || length >= INFINFS_PATH_MAX) {
        return INFINFS_INVALID;
    }

    char copy[INFINFS_PATH_MAX];
    memcpy(copy, path, length + 1U);

    while (length > 1U && copy[length - 1U] == '/') {
        copy[--length] = '\0';
    }

    char *slash = strrchr(copy, '/');
    if (slash == NULL || slash[1] == '\0') {
        return INFINFS_INVALID;
    }

    size_t name_length = strlen(slash + 1);
    if (name_length > INFINFS_NAME_MAX ||
        strcmp(slash + 1, ".") == 0 ||
        strcmp(slash + 1, "..") == 0) {
        return INFINFS_INVALID;
    }

    memcpy(name, slash + 1, name_length + 1U);

    if (slash == copy) {
        copy[1] = '\0';
    } else {
        *slash = '\0';
    }

    int index = resolve(copy);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_DIRECTORY) {
        return INFINFS_NOT_DIRECTORY;
    }

    *parent = (uint32_t)index;
    return INFINFS_OK;
}

static infinfs_status_t create_node(
    const char *path, infinfs_type_t type)
{
    uint32_t parent;
    char name[INFINFS_NAME_MAX + 1U];

    infinfs_status_t status =
        resolve_parent(path, &parent, name);
    if (status != INFINFS_OK) {
        return status;
    }

    if (find_child(parent, name) >= 0) {
        return INFINFS_EXISTS;
    }

    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        if (!nodes[i].used) {
            memset(&nodes[i], 0, sizeof(nodes[i]));
            memcpy(nodes[i].name, name, strlen(name) + 1U);
            nodes[i].parent = parent;
            nodes[i].type = type;
            nodes[i].used = 1;
            return INFINFS_OK;
        }
    }

    return INFINFS_NO_SPACE;
}

void infinfs_init(void)
{
    memset(nodes, 0, sizeof(nodes));
    nodes[0].used = 1;
    nodes[0].type = INFINFS_DIRECTORY;
    nodes[0].name[0] = '/';
}

infinfs_status_t infinfs_mkdir(const char *path)
{
    return create_node(path, INFINFS_DIRECTORY);
}

infinfs_status_t infinfs_create(const char *path)
{
    return create_node(path, INFINFS_FILE);
}

infinfs_status_t infinfs_write(
    const char *path, const void *data, size_t size)
{
    if (data == NULL && size != 0U) {
        return INFINFS_INVALID;
    }
    if (size > INFINFS_FILE_MAX) {
        return INFINFS_NO_SPACE;
    }

    int index = resolve(path);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_FILE) {
        return INFINFS_IS_DIRECTORY;
    }
    if (storage_backend == NULL || storage_backend->put == NULL) {
        return INFINFS_STORAGE_ERROR;
    }

    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    infinfs_status_t status = storage_backend->put(
        storage_backend->context, data, size, object_id);

    if (status != INFINFS_OK) {
        return status;
    }

    memcpy(nodes[index].object_id, object_id, sizeof(object_id));
    nodes[index].size = size;
    nodes[index].has_object = 1;
    return INFINFS_OK;
}


infinfs_status_t infinfs_lookup(
    const char *path,
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE],
    size_t *size)
{
    if (object_id == NULL || size == NULL) {
        return INFINFS_INVALID;
    }

    int index = resolve(path);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_FILE) {
        return INFINFS_IS_DIRECTORY;
    }
    if (!nodes[index].has_object) {
        return INFINFS_STORAGE_ERROR;
    }

    memcpy(object_id, nodes[index].object_id, INFINFS_OBJECT_ID_SIZE);
    *size = nodes[index].size;
    return INFINFS_OK;
}

infinfs_status_t infinfs_read_authorized(
    const char *path,
    uint64_t lease_id,
    const uint8_t expected_object_id[INFINFS_OBJECT_ID_SIZE],
    void *buffer, size_t capacity, size_t *size)
{
    if (size == NULL || expected_object_id == NULL || lease_id == 0U) {
        return INFINFS_INVALID;
    }

    int index = resolve(path);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_FILE) {
        return INFINFS_IS_DIRECTORY;
    }

    if (!nodes[index].has_object ||
        memcmp(nodes[index].object_id, expected_object_id,
               INFINFS_OBJECT_ID_SIZE) != 0) {
        return INFINFS_STORAGE_ERROR;
    }

    *size = nodes[index].size;
    if (capacity < nodes[index].size) {
        return INFINFS_BUFFER_SMALL;
    }
    if (nodes[index].size == 0U) {
        return INFINFS_OK;
    }
    if (buffer == NULL || storage_backend == NULL ||
        storage_backend->get == NULL) {
        return INFINFS_STORAGE_ERROR;
    }

    size_t actual_size = 0U;
    infinfs_status_t status = storage_backend->get(
        storage_backend->context, lease_id, nodes[index].object_id,
        buffer, capacity, &actual_size);

    if (status != INFINFS_OK) {
        return status;
    }
    if (actual_size != nodes[index].size) {
        return INFINFS_STORAGE_ERROR;
    }

    *size = actual_size;
    return INFINFS_OK;
}

/* Host-side compatibility helper for unit tests. */
infinfs_status_t infinfs_read(
    const char *path, void *buffer,
    size_t capacity, size_t *size)
{
    (void)buffer;
    (void)capacity;

    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    infinfs_status_t status = infinfs_lookup(path, object_id, size);
    if (status != INFINFS_OK) {
        return status;
    }

    return *size == 0U ? INFINFS_OK : INFINFS_INVALID;
}

infinfs_status_t infinfs_list(
    const char *path, infinfs_entry_t *entries,
    size_t capacity, size_t *count)
{
    if (count == NULL) {
        return INFINFS_INVALID;
    }

    int index = resolve(path);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_DIRECTORY) {
        return INFINFS_NOT_DIRECTORY;
    }

    size_t total = 0U;
    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        if (!nodes[i].used || nodes[i].parent != (uint32_t)index) {
            continue;
        }

        if (total >= capacity || entries == NULL) {
            *count = total + 1U;
            return INFINFS_BUFFER_SMALL;
        }

        memcpy(entries[total].name, nodes[i].name,
               sizeof(entries[total].name));
        entries[total].type = nodes[i].type;
        entries[total].size = nodes[i].size;
        total++;
    }

    *count = total;
    return INFINFS_OK;
}

static infinfs_status_t remove_node(
    const char *path, infinfs_type_t expected)
{
    int index = resolve(path);
    if (index <= 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != expected) {
        return expected == INFINFS_FILE
            ? INFINFS_IS_DIRECTORY : INFINFS_NOT_DIRECTORY;
    }

    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        if (nodes[i].used && nodes[i].parent == (uint32_t)index) {
            return INFINFS_NOT_EMPTY;
        }
    }

    memset(&nodes[index], 0, sizeof(nodes[index]));
    return INFINFS_OK;
}

infinfs_status_t infinfs_remove(const char *path)
{
    return remove_node(path, INFINFS_FILE);
}

infinfs_status_t infinfs_rmdir(const char *path)
{
    return remove_node(path, INFINFS_DIRECTORY);
}
