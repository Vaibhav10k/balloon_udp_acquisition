#define _POSIX_C_SOURCE 200809L

#include "mission_id_allocator.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define CHILD_COUNT 8U
#define TEST_PATH_CAP 4096U

static unsigned int g_tests_run;
static unsigned int g_tests_passed;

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
    DWORD length = GetTempPathA((DWORD)sizeof(temp_path), temp_path);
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
    const char template_path[] = "/tmp/hab_id_allocator_XXXXXX";
    if (sizeof(template_path) > capacity) {
        return 0;
    }
    memcpy(path, template_path, sizeof(template_path));
    return mkdtemp(path) != NULL;
#endif
}

static void remove_test_directory(const char *root) {
    char path[TEST_PATH_CAP];
    unsigned int i;
    static const char *const files[] = {
        ".mission_id_allocator.state",
        ".mission_id_allocator.lock",
        ".mission_id_allocator.tmp",
        "mission_000001"
    };

    for (i = 0U; i < (unsigned int)(sizeof(files) / sizeof(files[0])); ++i) {
        if (path_join(path, sizeof(path), root, files[i])) {
#ifdef _WIN32
            if (i == 3U) {
                (void)RemoveDirectoryA(path);
            } else {
                (void)DeleteFileA(path);
            }
#else
            if (i == 3U) {
                (void)rmdir(path);
            } else {
                (void)unlink(path);
            }
#endif
        }
    }
    for (i = 0U; i < CHILD_COUNT; ++i) {
        char leaf[32];
        if (snprintf(leaf, sizeof(leaf), "child_%u.txt", i) > 0 &&
            path_join(path, sizeof(path), root, leaf)) {
#ifdef _WIN32
            (void)DeleteFileA(path);
#else
            (void)unlink(path);
#endif
        }
    }
#ifdef _WIN32
    (void)RemoveDirectoryA(root);
#else
    (void)rmdir(root);
#endif
}

static uint32_t test_crc32(const unsigned char *data, size_t length) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    size_t i;
    unsigned int bit;
    for (i = 0U; i < length; ++i) {
        crc ^= (uint32_t)data[i];
        for (bit = 0U; bit < 8U; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (UINT32_C(0xEDB88320) & mask);
        }
    }
    return ~crc;
}

static int write_state_fixture(const char *root, unsigned int version,
                               uint32_t high_water, int corrupt_checksum) {
    char path[TEST_PATH_CAP];
    char body[128];
    char text[160];
    int body_length;
    int text_length;
    uint32_t checksum;
    FILE *file;

    if (!path_join(path, sizeof(path), root, ".mission_id_allocator.state")) {
        return 0;
    }
    body_length = snprintf(body, sizeof(body),
                           "HAB-MISSION-ID-ALLOCATOR\n%u\n%010" PRIu32 "\n",
                           version, high_water);
    if (body_length < 0 || (size_t)body_length >= sizeof(body)) {
        return 0;
    }
    checksum = test_crc32((const unsigned char *)body, (size_t)body_length);
    if (corrupt_checksum) {
        checksum ^= UINT32_C(1);
    }
    text_length = snprintf(text, sizeof(text), "%s%08" PRIX32 "\n", body,
                           checksum);
    if (text_length < 0 || (size_t)text_length >= sizeof(text)) {
        return 0;
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        return 0;
    }
    if (fwrite(text, 1U, (size_t)text_length, file) != (size_t)text_length) {
        (void)fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int create_mission_directory(const char *root, uint32_t id) {
    char leaf[32];
    char path[TEST_PATH_CAP];
    if (snprintf(leaf, sizeof(leaf), "mission_%06" PRIu32, id) < 0 ||
        !path_join(path, sizeof(path), root, leaf)) {
        return 0;
    }
#ifdef _WIN32
    return CreateDirectoryA(path, NULL) != 0;
#else
    return mkdir(path, (mode_t)0700) == 0;
#endif
}

static int test_first_allocation_is_one(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 99U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_id_allocator_reserve(root, &id) == MISSION_ID_ALLOCATOR_OK && id == 1U;
    remove_test_directory(root);
    return ok;
}

static int test_sequential_allocations(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 0U;
    unsigned int expected;
    int ok = 1;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    for (expected = 1U; expected <= 4U; ++expected) {
        if (mission_id_allocator_reserve(root, &id) != MISSION_ID_ALLOCATOR_OK ||
            id != expected) {
            ok = 0;
            break;
        }
    }
    remove_test_directory(root);
    return ok;
}

static int test_state_persists_between_calls(void) {
    char root[TEST_PATH_CAP];
    uint32_t first = 0U;
    uint32_t second = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_id_allocator_reserve(root, &first) == MISSION_ID_ALLOCATOR_OK &&
         mission_id_allocator_reserve(root, &second) == MISSION_ID_ALLOCATOR_OK &&
         first == 1U && second == 2U;
    remove_test_directory(root);
    return ok;
}

static int test_deleted_mission_directory_does_not_reuse_id(void) {
    char root[TEST_PATH_CAP];
    uint32_t first = 0U;
    uint32_t second = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_id_allocator_reserve(root, &first) == MISSION_ID_ALLOCATOR_OK &&
         first == 1U && create_mission_directory(root, first);
    if (ok) {
#ifdef _WIN32
        char path[TEST_PATH_CAP];
        ok = path_join(path, sizeof(path), root, "mission_000001") &&
             RemoveDirectoryA(path) != 0;
#else
        char path[TEST_PATH_CAP];
        ok = path_join(path, sizeof(path), root, "mission_000001") &&
             rmdir(path) == 0;
#endif
    }
    if (ok) {
        ok = mission_id_allocator_reserve(root, &second) == MISSION_ID_ALLOCATOR_OK &&
             second == 2U;
    }
    remove_test_directory(root);
    return ok;
}

static int test_failed_mission_directory_creation_does_not_reuse_id(void) {
    char root[TEST_PATH_CAP];
    uint32_t first = 0U;
    uint32_t second = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_id_allocator_reserve(root, &first) == MISSION_ID_ALLOCATOR_OK &&
         first == 1U && create_mission_directory(root, first);
    /* A repeated directory creation would fail because the reserved ID exists. */
    if (ok) {
        ok = !create_mission_directory(root, first) &&
             mission_id_allocator_reserve(root, &second) == MISSION_ID_ALLOCATOR_OK &&
             second == 2U;
    }
    remove_test_directory(root);
    return ok;
}

static int test_missing_state_with_mission_directory_fails(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 77U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = create_mission_directory(root, 1U) &&
         mission_id_allocator_reserve(root, &id) ==
             MISSION_ID_ALLOCATOR_ERR_STATE_MISSING_WITH_MISSIONS && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int test_corrupt_state_fails_safely(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 77U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = write_state_fixture(root, 1U, 3U, 1) &&
         mission_id_allocator_reserve(root, &id) ==
             MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int test_unsupported_version_fails_safely(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 77U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = write_state_fixture(root, 2U, 3U, 0) &&
         mission_id_allocator_reserve(root, &id) ==
             MISSION_ID_ALLOCATOR_ERR_UNSUPPORTED_VERSION && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int test_invalid_arguments_are_rejected(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 77U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_id_allocator_reserve(NULL, &id) ==
             MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT &&
         mission_id_allocator_reserve(root, NULL) ==
             MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT &&
         mission_id_allocator_reserve("", &id) ==
             MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int test_id_exhaustion(void) {
    char root[TEST_PATH_CAP];
    uint32_t id = 77U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = write_state_fixture(root, 1U, UINT32_MAX, 0) &&
         mission_id_allocator_reserve(root, &id) ==
             MISSION_ID_ALLOCATOR_ERR_ID_EXHAUSTED && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int child_reserve(const char *root, const char *result_path) {
    uint32_t id = 0U;
    FILE *file;
    if (mission_id_allocator_reserve(root, &id) != MISSION_ID_ALLOCATOR_OK) {
        return 1;
    }
    file = fopen(result_path, "wb");
    if (file == NULL) {
        return 2;
    }
    if (fprintf(file, "%" PRIu32 "\n", id) < 0 || fclose(file) != 0) {
        return 3;
    }
    return 0;
}

static int test_cross_process_allocations_are_unique(const char *program_path) {
    char root[TEST_PATH_CAP];
    uint32_t seen[CHILD_COUNT + 1U] = {0U};
    unsigned int i;
    int ok = 1;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
#ifdef _WIN32
    {
        PROCESS_INFORMATION processes[CHILD_COUNT];
        STARTUPINFOA startup;
        char executable[MAX_PATH];
        DWORD executable_length = GetModuleFileNameA(NULL, executable,
                                                     (DWORD)sizeof(executable));
        if (executable_length == 0U || executable_length >= sizeof(executable)) {
            remove_test_directory(root);
            return 0;
        }
        memset(processes, 0, sizeof(processes));
        memset(&startup, 0, sizeof(startup));
        startup.cb = sizeof(startup);
        for (i = 0U; i < CHILD_COUNT; ++i) {
            char output_leaf[32];
            char output_path[TEST_PATH_CAP];
            char command[32768];
            int written;
            if (snprintf(output_leaf, sizeof(output_leaf), "child_%u.txt", i) < 0 ||
                !path_join(output_path, sizeof(output_path), root, output_leaf)) {
                ok = 0;
                break;
            }
            written = snprintf(command, sizeof(command),
                               "\"%s\" --allocator-child \"%s\" \"%s\"",
                               executable, root, output_path);
            if (written < 0 || (size_t)written >= sizeof(command) ||
                !CreateProcessA(NULL, command, NULL, NULL, FALSE, 0U, NULL, NULL,
                                &startup, &processes[i])) {
                ok = 0;
                break;
            }
        }
        for (unsigned int j = 0U; j < i; ++j) {
            if (WaitForSingleObject(processes[j].hProcess, INFINITE) != WAIT_OBJECT_0) {
                ok = 0;
            } else {
                DWORD exit_code = 1U;
                if (!GetExitCodeProcess(processes[j].hProcess, &exit_code) ||
                    exit_code != 0U) {
                    ok = 0;
                }
            }
            CloseHandle(processes[j].hThread);
            CloseHandle(processes[j].hProcess);
        }
    }
#else
    {
        pid_t children[CHILD_COUNT];
        unsigned int created = 0U;
        for (i = 0U; i < CHILD_COUNT; ++i) {
            pid_t child = fork();
            if (child < 0) {
                ok = 0;
                break;
            }
            if (child == 0) {
                char output_leaf[32];
                char output_path[TEST_PATH_CAP];
                int status;
                if (snprintf(output_leaf, sizeof(output_leaf), "child_%u.txt", i) < 0 ||
                    !path_join(output_path, sizeof(output_path), root, output_leaf)) {
                    _exit(4);
                }
                status = child_reserve(root, output_path);
                _exit(status);
            }
            children[created++] = child;
        }
        for (i = 0U; i < created; ++i) {
            int status;
            if (waitpid(children[i], &status, 0) != children[i] ||
                !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                ok = 0;
            }
        }
        if (created != CHILD_COUNT) {
            ok = 0;
        }
    }
#endif
    for (i = 0U; i < CHILD_COUNT; ++i) {
        char leaf[32];
        char output_path[TEST_PATH_CAP];
        FILE *file;
        unsigned int id;
        if (snprintf(leaf, sizeof(leaf), "child_%u.txt", i) < 0 ||
            !path_join(output_path, sizeof(output_path), root, leaf)) {
            ok = 0;
            continue;
        }
        file = fopen(output_path, "rb");
        if (file == NULL || fscanf(file, "%u", &id) != 1 || id == 0U ||
            id > CHILD_COUNT || seen[id] != 0U) {
            ok = 0;
        } else {
            seen[id] = 1U;
        }
        if (file != NULL) {
            (void)fclose(file);
        }
    }
    for (i = 1U; i <= CHILD_COUNT; ++i) {
        if (seen[i] != 1U) {
            ok = 0;
        }
    }
    if (ok) {
        uint32_t next_id = 0U;
        if (mission_id_allocator_reserve(root, &next_id) != MISSION_ID_ALLOCATOR_OK ||
            next_id != CHILD_COUNT + 1U) {
            ok = 0;
        }
    }
    (void)program_path;
    remove_test_directory(root);
    return ok;
}

static int test_interrupted_temporary_state_fails_safely(void) {
    char root[TEST_PATH_CAP];
    char temp_path[TEST_PATH_CAP];
    uint32_t id = 77U;
    FILE *file;
    int ok;
    if (!create_test_directory(root, sizeof(root)) ||
        !path_join(temp_path, sizeof(temp_path), root,
                   ".mission_id_allocator.tmp")) {
        return 0;
    }
    file = fopen(temp_path, "wb");
    if (file == NULL) {
        remove_test_directory(root);
        return 0;
    }
    (void)fputs("incomplete reservation", file);
    (void)fclose(file);
    ok = mission_id_allocator_reserve(root, &id) ==
             MISSION_ID_ALLOCATOR_ERR_AMBIGUOUS_TEMPORARY && id == 77U;
    remove_test_directory(root);
    return ok;
}

static int run_test(const char *name, int (*test)(void)) {
    const int passed = test();
    ++g_tests_run;
    if (passed) {
        ++g_tests_passed;
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
    }
    return passed;
}

int main(int argc, char *argv[]) {
    int failures = 0;
    if (argc == 4 && strcmp(argv[1], "--allocator-child") == 0) {
        return child_reserve(argv[2], argv[3]);
    }
    failures += !run_test("first_allocation_is_one", test_first_allocation_is_one);
    failures += !run_test("sequential_allocations", test_sequential_allocations);
    failures += !run_test("state_persists_between_calls", test_state_persists_between_calls);
    failures += !run_test("deleted_mission_directory_does_not_reuse_id",
                          test_deleted_mission_directory_does_not_reuse_id);
    failures += !run_test("failed_mission_directory_creation_does_not_reuse_id",
                          test_failed_mission_directory_creation_does_not_reuse_id);
    failures += !run_test("missing_state_with_mission_directory_fails",
                          test_missing_state_with_mission_directory_fails);
    failures += !run_test("corrupt_state_fails_safely", test_corrupt_state_fails_safely);
    failures += !run_test("unsupported_version_fails_safely",
                          test_unsupported_version_fails_safely);
    failures += !run_test("invalid_arguments_are_rejected",
                          test_invalid_arguments_are_rejected);
    failures += !run_test("id_exhaustion", test_id_exhaustion);
    {
        int passed = test_cross_process_allocations_are_unique(argv[0]);
        ++g_tests_run;
        if (passed) {
            ++g_tests_passed;
            printf("PASS: cross_process_allocations_are_unique\n");
        } else {
            ++failures;
            printf("FAIL: cross_process_allocations_are_unique\n");
        }
    }
    failures += !run_test("interrupted_temporary_state_fails_safely",
                          test_interrupted_temporary_state_fails_safely);
    printf("\nTests run: %u, passed: %u, failed: %d\n",
           g_tests_run, g_tests_passed, failures);
    return failures == 0 ? 0 : 1;
}
