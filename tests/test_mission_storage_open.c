#define _POSIX_C_SOURCE 200809L

#include "mission_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define TEST_PATH_CAP 4096U

static unsigned int tests_run;
static unsigned int tests_passed;

static int path_join(char *out, size_t capacity, const char *root,
                     const char *leaf) {
    const size_t root_length = strlen(root);
    int needs_separator;
    int written;
#ifdef _WIN32
    needs_separator = root_length > 0U && root[root_length - 1U] != '\\' &&
                      root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "\\" : "", leaf);
#else
    needs_separator = root_length > 0U && root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "/" : "", leaf);
#endif
    return written >= 0 && (size_t)written < capacity;
}

static int create_test_directory(char *path, size_t capacity) {
#ifdef _WIN32
    char temp_path[MAX_PATH];
    char temp_file[MAX_PATH];
    const DWORD length = GetTempPathA((DWORD)sizeof(temp_path), temp_path);
    if (length == 0U || length >= (DWORD)sizeof(temp_path) ||
        GetTempFileNameA(temp_path, "hab", 0U, temp_file) == 0U ||
        DeleteFileA(temp_file) == 0 || CreateDirectoryA(temp_file, NULL) == 0) {
        return 0;
    }
    if (strlen(temp_file) >= capacity) {
        (void)RemoveDirectoryA(temp_file);
        return 0;
    }
    strcpy(path, temp_file);
    return 1;
#else
    char template_path[] = "/tmp/hab_mission_storage_XXXXXX";
    if (sizeof(template_path) > capacity) {
        return 0;
    }
    memcpy(path, template_path, sizeof(template_path));
    return mkdtemp(path) != NULL;
#endif
}

static int is_directory(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static int is_file(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISREG(status.st_mode);
#endif
}

static int remove_directory(const char *path) {
#ifdef _WIN32
    return RemoveDirectoryA(path) != 0;
#else
    return rmdir(path) == 0;
#endif
}

static int remove_file(const char *path) {
#ifdef _WIN32
    return DeleteFileA(path) != 0;
#else
    return unlink(path) == 0;
#endif
}

static void remove_test_tree(const char *root) {
    char path[TEST_PATH_CAP];
    unsigned int id;
    static const char *const allocator_files[] = {
        ".mission_id_allocator.state",
        ".mission_id_allocator.lock",
        ".mission_id_allocator.tmp"
    };
    size_t i;

    for (id = 1U; id <= 4U; ++id) {
        char leaf[32];
        if (snprintf(leaf, sizeof(leaf), "mission_%06u", id) > 0 &&
            path_join(path, sizeof(path), root, leaf)) {
            (void)remove_directory(path);
        }
    }
    for (i = 0U; i < sizeof(allocator_files) / sizeof(allocator_files[0]); ++i) {
        if (path_join(path, sizeof(path), root, allocator_files[i])) {
            (void)remove_file(path);
        }
    }
    if (path_join(path, sizeof(path), root, "mission_000001")) {
        (void)remove_file(path);
    }
#ifdef _WIN32
    (void)RemoveDirectoryA(root);
#else
    (void)rmdir(root);
#endif
}

static int mission_config(mission_storage_config_t *config, const char *root) {
    config->root_directory = root;
    config->chunk_size_bytes = MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES;
    config->sync_interval_ms = MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS;
    return 1;
}

static int open_mission(mission_storage_t *storage, const char *root,
                        uint32_t *mission_id) {
    mission_storage_config_t config;
    (void)mission_config(&config, root);
    return mission_storage_open(storage, &config, mission_id);
}

static int test_first_mission_is_one(void) {
    char root[TEST_PATH_CAP];
    char mission_path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&storage, root, &id) == MISSION_STORAGE_OK && id == 1U &&
         path_join(mission_path, sizeof(mission_path), root, "mission_000001") &&
         is_directory(mission_path);
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_second_mission_is_two(void) {
    char root[TEST_PATH_CAP];
    char mission_path[TEST_PATH_CAP];
    mission_storage_t first = MISSION_STORAGE_INITIALIZER;
    mission_storage_t second = MISSION_STORAGE_INITIALIZER;
    uint32_t first_id = 0U;
    uint32_t second_id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&first, root, &first_id) == MISSION_STORAGE_OK &&
         mission_storage_cleanup(&first) == MISSION_STORAGE_OK &&
         open_mission(&second, root, &second_id) == MISSION_STORAGE_OK &&
         second_id == 2U && first_id == 1U &&
         path_join(mission_path, sizeof(mission_path), root, "mission_000002") &&
         is_directory(mission_path);
    (void)mission_storage_cleanup(&first);
    (void)mission_storage_cleanup(&second);
    remove_test_tree(root);
    return ok;
}

static int test_ids_persist_after_context_reinitialization(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t first = MISSION_STORAGE_INITIALIZER;
    mission_storage_t second = MISSION_STORAGE_INITIALIZER;
    uint32_t first_id = 0U;
    uint32_t second_id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&first, root, &first_id) == MISSION_STORAGE_OK &&
         mission_storage_cleanup(&first) == MISSION_STORAGE_OK &&
         open_mission(&second, root, &second_id) == MISSION_STORAGE_OK &&
         first_id == 1U && second_id == 2U;
    (void)mission_storage_cleanup(&first);
    (void)mission_storage_cleanup(&second);
    remove_test_tree(root);
    return ok;
}

static int test_mission_directory_is_created(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&storage, root, &id) == MISSION_STORAGE_OK &&
         path_join(path, sizeof(path), root, "mission_000001") && is_directory(path);
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_existing_root_is_accepted(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = is_directory(root) &&
         open_mission(&storage, root, &id) == MISSION_STORAGE_OK && id == 1U;
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_missing_root_is_rejected_without_creation(void) {
    char root[TEST_PATH_CAP];
    char missing_root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 91U;
    int ok;
    if (!create_test_directory(root, sizeof(root)) ||
        !path_join(missing_root, sizeof(missing_root), root, "missing_root")) {
        return 0;
    }
    ok = !is_directory(missing_root) &&
         open_mission(&storage, missing_root, &id) == MISSION_STORAGE_ERR_DIRECTORY &&
         !is_directory(missing_root) && id == 91U;
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_invalid_configuration_is_rejected(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_config_t config;
    uint32_t id = 91U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    (void)mission_config(&config, root);
    ok = mission_storage_open(NULL, &config, &id) == MISSION_STORAGE_ERR_NULL_POINTER &&
         mission_storage_open(&storage, NULL, &id) == MISSION_STORAGE_ERR_NULL_POINTER &&
         mission_storage_open(&storage, &config, NULL) == MISSION_STORAGE_ERR_NULL_POINTER;
    config.root_directory = NULL;
    ok = ok && mission_storage_open(&storage, &config, &id) ==
                   MISSION_STORAGE_ERR_INVALID_CONFIG;
    config.root_directory = "";
    ok = ok && mission_storage_open(&storage, &config, &id) ==
                   MISSION_STORAGE_ERR_INVALID_CONFIG;
    config.root_directory = root;
    config.chunk_size_bytes = (uint64_t)HAB_PACKET_SIZE - 1U;
    ok = ok && mission_storage_open(&storage, &config, &id) ==
                   MISSION_STORAGE_ERR_INVALID_CONFIG && id == 91U;
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_already_open_context_is_rejected(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t first_id = 0U;
    uint32_t second_id = 91U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&storage, root, &first_id) == MISSION_STORAGE_OK &&
         mission_storage_open(&storage,
             &(mission_storage_config_t){root,
                 MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                 MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS},
             &second_id) == MISSION_STORAGE_ERR_ALREADY_OPEN &&
         first_id == 1U && second_id == 91U;
    (void)mission_storage_cleanup(&storage);
    remove_test_tree(root);
    return ok;
}

static int test_cleanup_preserves_mission_data(void) {
    char root[TEST_PATH_CAP];
    char mission_path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_mission(&storage, root, &id) == MISSION_STORAGE_OK &&
         path_join(mission_path, sizeof(mission_path), root, "mission_000001") &&
         mission_storage_cleanup(&storage) == MISSION_STORAGE_OK &&
         is_directory(mission_path) && storage.implementation == NULL &&
         mission_storage_cleanup(&storage) == MISSION_STORAGE_OK;
    remove_test_tree(root);
    return ok;
}

static int test_reserved_id_not_reused_after_directory_creation_failure(void) {
    char root[TEST_PATH_CAP];
    char blocker_path[TEST_PATH_CAP];
    char mission_two_path[TEST_PATH_CAP];
    mission_storage_t failed = MISSION_STORAGE_INITIALIZER;
    mission_storage_t next = MISSION_STORAGE_INITIALIZER;
    mission_storage_config_t config;
    uint32_t failed_id = 91U;
    uint32_t next_id = 0U;
    FILE *blocker;
    int ok;
    if (!create_test_directory(root, sizeof(root)) ||
        !path_join(blocker_path, sizeof(blocker_path), root, "mission_000001")) {
        return 0;
    }
    blocker = fopen(blocker_path, "wb");
    if (blocker == NULL) {
        remove_test_tree(root);
        return 0;
    }
    if (fclose(blocker) != 0) {
        remove_test_tree(root);
        return 0;
    }
    (void)mission_config(&config, root);
    ok = mission_storage_open(&failed, &config, &failed_id) ==
             MISSION_STORAGE_ERR_MISSION_EXISTS && failed_id == 91U &&
         is_file(blocker_path) && remove_file(blocker_path) &&
         open_mission(&next, root, &next_id) == MISSION_STORAGE_OK &&
         next_id == 2U &&
         path_join(mission_two_path, sizeof(mission_two_path), root,
                   "mission_000002") && is_directory(mission_two_path);
    (void)mission_storage_cleanup(&failed);
    (void)mission_storage_cleanup(&next);
    remove_test_tree(root);
    return ok;
}

static void report_test(const char *name, int passed) {
    ++tests_run;
    if (passed) {
        ++tests_passed;
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
    }
}

int main(void) {
    report_test("first_mission_is_one", test_first_mission_is_one());
    report_test("second_mission_is_two", test_second_mission_is_two());
    report_test("ids_persist_after_context_reinitialization",
                test_ids_persist_after_context_reinitialization());
    report_test("mission_directory_is_created", test_mission_directory_is_created());
    report_test("existing_root_is_accepted", test_existing_root_is_accepted());
    report_test("missing_root_is_rejected_without_creation",
                test_missing_root_is_rejected_without_creation());
    report_test("invalid_configuration_is_rejected",
                test_invalid_configuration_is_rejected());
    report_test("already_open_context_is_rejected",
                test_already_open_context_is_rejected());
    report_test("cleanup_preserves_mission_data", test_cleanup_preserves_mission_data());
    report_test("reserved_id_not_reused_after_directory_creation_failure",
                test_reserved_id_not_reused_after_directory_creation_failure());
    printf("\nTests run: %u, passed: %u, failed: %u\n",
           tests_run, tests_passed, tests_run - tests_passed);
    return tests_run == tests_passed ? 0 : 1;
}
