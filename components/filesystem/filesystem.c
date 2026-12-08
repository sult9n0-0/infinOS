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

static int restore_name_valid(const char *name)
{
    size_t length = 0U;

    while (length <= INFINFS_NAME_MAX && name[length] != '\0') {
        unsigned char c = (unsigned char)name[length];

        if (c == '/' || c < 0x20U) {
            return 0;
        }

        length++;
    }

    if (length == 0U || length > INFINFS_NAME_MAX ||
        strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }

    /* Require canonical zero-filled bytes after the terminator. */
    for (size_t i = length + 1U; i <= INFINFS_NAME_MAX; i++) {
        if (name[i] != '\0') {
            return 0;
        }
    }

    return 1;
}

infinfs_status_t infinfs_snapshot(
    infinfs_restore_node_t snapshot[INFINFS_MAX_NODES])
{
    if (snapshot == NULL) {
        return INFINFS_INVALID;
    }

    memset(snapshot, 0,
           sizeof(infinfs_restore_node_t) * INFINFS_MAX_NODES);

    for (uint32_t i = 0U; i < INFINFS_MAX_NODES; i++) {
        if (!nodes[i].used) {
            continue;
        }

        snapshot[i].state = 1U;
        snapshot[i].type = (uint32_t)nodes[i].type;
        snapshot[i].parent = nodes[i].parent;
        snapshot[i].size = (uint32_t)nodes[i].size;

        memcpy(snapshot[i].name, nodes[i].name,
               sizeof(snapshot[i].name));
        memcpy(snapshot[i].object_id, nodes[i].object_id,
               INFINFS_OBJECT_ID_SIZE);
    }

    return INFINFS_OK;
}

infinfs_status_t infinfs_restore(
    const infinfs_restore_node_t restored[INFINFS_MAX_NODES])
{
    if (restored == NULL) {
        return INFINFS_INVALID;
    }

    infinfs_node_t candidate[INFINFS_MAX_NODES];
    memset(candidate, 0, sizeof(candidate));

    /* Validate canonical root metadata. */
    const infinfs_restore_node_t *root = &restored[0];

    if (root->state != 1U ||
        root->type != (uint32_t)INFINFS_DIRECTORY ||
        root->parent != 0U ||
        root->name[0] != '/' ||
        root->name[1] != '\0' ||
        root->size != 0U) {
        return INFINFS_INVALID;
    }

    for (uint32_t j = 2U; j <= INFINFS_NAME_MAX; j++) {
        if (root->name[j] != '\0') {
            return INFINFS_INVALID;
        }
    }

    for (uint32_t j = 0U; j < INFINFS_OBJECT_ID_SIZE; j++) {
        if (root->object_id[j] != 0U) {
            return INFINFS_INVALID;
        }
    }

    candidate[0].used = 1;
    candidate[0].type = INFINFS_DIRECTORY;
    candidate[0].name[0] = '/';

    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        const infinfs_restore_node_t *source = &restored[i];

        if (source->state == 0U) {
            continue;
        }

        if (source->state != 1U ||
            (source->type != (uint32_t)INFINFS_DIRECTORY &&
             source->type != (uint32_t)INFINFS_FILE) ||
            source->parent >= INFINFS_MAX_NODES ||
            source->parent == i ||
            !restore_name_valid(source->name) ||
            source->size > INFINFS_FILE_MAX) {
            return INFINFS_INVALID;
        }

        if (source->type == (uint32_t)INFINFS_DIRECTORY) {
            if (source->size != 0U) {
                return INFINFS_INVALID;
            }

            for (uint32_t j = 0U;
                 j < INFINFS_OBJECT_ID_SIZE; j++) {
                if (source->object_id[j] != 0U) {
                    return INFINFS_INVALID;
                }
            }
        }

        infinfs_node_t *destination = &candidate[i];

        memcpy(destination->name, source->name,
               strlen(source->name) + 1U);
        destination->parent = source->parent;
        destination->type = (infinfs_type_t)source->type;
        destination->size = source->size;
        memcpy(destination->object_id, source->object_id,
               INFINFS_OBJECT_ID_SIZE);

        uint8_t nonzero = 0U;
        for (uint32_t j = 0U; j < INFINFS_OBJECT_ID_SIZE; j++) {
            nonzero |= source->object_id[j];
        }

        if (source->type == (uint32_t)INFINFS_FILE &&
            source->size != 0U && nonzero == 0U) {
            return INFINFS_INVALID;
        }

        destination->has_object =
            source->type == (uint32_t)INFINFS_FILE &&
            nonzero != 0U;
        destination->used = 1;
    }

    /* Validate parent directories, duplicate names, and reachability. */
    for (uint32_t i = 1U; i < INFINFS_MAX_NODES; i++) {
        if (!candidate[i].used) {
            continue;
        }

        uint32_t parent = candidate[i].parent;

        if (!candidate[parent].used ||
            candidate[parent].type != INFINFS_DIRECTORY) {
            return INFINFS_INVALID;
        }

        for (uint32_t j = 1U; j < i; j++) {
            if (candidate[j].used &&
                candidate[j].parent == parent &&
                strcmp(candidate[j].name, candidate[i].name) == 0) {
                return INFINFS_INVALID;
            }
        }

        uint32_t current = i;
        uint32_t depth = 0U;

        while (current != 0U) {
            if (depth++ >= INFINFS_MAX_NODES ||
                !candidate[current].used) {
                return INFINFS_INVALID;
            }

            current = candidate[current].parent;
        }
    }

    /* Publish only after every node passes validation. */
    memcpy(nodes, candidate, sizeof(candidate));

    return INFINFS_OK;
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
        infinfs_status_t create_status = infinfs_create(path);
        if (create_status != INFINFS_OK) {
            return create_status;
        }
        index = resolve(path);
        if (index < 0) {
            return INFINFS_NOT_FOUND;
        }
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
    if (!nodes[index].has_object && nodes[index].size != 0U) {
        return INFINFS_STORAGE_ERROR;
    }

    if (nodes[index].has_object) {
        memcpy(object_id, nodes[index].object_id, INFINFS_OBJECT_ID_SIZE);
    } else {
        memset(object_id, 0, INFINFS_OBJECT_ID_SIZE);
    }

    *size = nodes[index].size;
    return INFINFS_OK;
}

infinfs_status_t infinfs_read_authorized(
    const char *path,
    uint64_t lease_id,
    const uint8_t expected_object_id[INFINFS_OBJECT_ID_SIZE],
    void *buffer, size_t capacity, size_t *size)
{
    if (size == NULL || expected_object_id == NULL) {
        return INFINFS_INVALID;
    }

    int index = resolve(path);
    if (index < 0) {
        return INFINFS_NOT_FOUND;
    }
    if (nodes[index].type != INFINFS_FILE) {
        return INFINFS_IS_DIRECTORY;
    }

    *size = nodes[index].size;

    if (nodes[index].size == 0U) {
        uint8_t zero_object_id[INFINFS_OBJECT_ID_SIZE] = {0};
        const uint8_t *actual_id = nodes[index].has_object
            ? nodes[index].object_id : zero_object_id;

        if (memcmp(actual_id, expected_object_id,
                   INFINFS_OBJECT_ID_SIZE) != 0) {
            return INFINFS_STORAGE_ERROR;
        }

        return INFINFS_OK;
    }

    if (lease_id == 0U) {
        return INFINFS_INVALID;
    }

    if (!nodes[index].has_object ||
        memcmp(nodes[index].object_id, expected_object_id,
               INFINFS_OBJECT_ID_SIZE) != 0) {
        return INFINFS_STORAGE_ERROR;
    }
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


infinfs_status_t infinfs_collect_object_ids(
    uint8_t object_ids[INFINFS_MAX_NODES][INFINFS_OBJECT_ID_SIZE],
    size_t *count)
{
    if (object_ids == NULL || count == NULL) {
        return INFINFS_INVALID;
    }

    *count = 0U;

    for (uint32_t i = 0U; i < INFINFS_MAX_NODES; i++) {
        if (!nodes[i].used ||
            nodes[i].type != INFINFS_FILE ||
            !nodes[i].has_object) {
            continue;
        }

        int duplicate = 0;

        for (size_t j = 0U; j < *count; j++) {
            if (memcmp(object_ids[j], nodes[i].object_id,
                       INFINFS_OBJECT_ID_SIZE) == 0) {
                duplicate = 1;
                break;
            }
        }

        if (duplicate) {
            continue;
        }

        memcpy(object_ids[*count], nodes[i].object_id,
               INFINFS_OBJECT_ID_SIZE);
        (*count)++;
    }

    return INFINFS_OK;
}
