#define _POSIX_C_SOURCE 200809L

#include "mission_id_allocator.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#define ALLOCATOR_STATE_NAME ".mission_id_allocator.state"
#define ALLOCATOR_LOCK_NAME ".mission_id_allocator.lock"
#define ALLOCATOR_TEMP_NAME  ".mission_id_allocator.tmp"
#define ALLOCATOR_MAGIC      "HAB-MISSION-ID-ALLOCATOR\n"
#define ALLOCATOR_VERSION    1U
#define ALLOCATOR_PATH_CAP   4096U
#define ALLOCATOR_STATE_CAP  128U

typedef struct {
    char state[ALLOCATOR_PATH_CAP];
    char lock[ALLOCATOR_PATH_CAP];
    char temporary[ALLOCATOR_PATH_CAP];
} allocator_paths_t;

static uint32_t crc32_bytes(const unsigned char *data, size_t length) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    size_t i;
    unsigned int bit;

    for (i = 0; i < length; ++i) {
        crc ^= (uint32_t)data[i];
        for (bit = 0; bit < 8U; ++bit) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (UINT32_C(0xEDB88320) & mask);
        }
    }
    return ~crc;
}

static int make_path(char *out, size_t capacity, const char *root,
                     const char *name) {
    size_t root_length;
    int needs_separator;
    int written;

    if (out == NULL || root == NULL || name == NULL || capacity == 0U) {
        return 0;
    }
    root_length = strlen(root);
    if (root_length == 0U) {
        return 0;
    }
#ifdef _WIN32
    needs_separator = root[root_length - 1U] != '\\' &&
                      root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "\\" : "", name);
#else
    needs_separator = root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "/" : "", name);
#endif
    return written >= 0 && (size_t)written < capacity;
}

static int build_paths(allocator_paths_t *paths, const char *root) {
    return make_path(paths->state, sizeof(paths->state), root,
                     ALLOCATOR_STATE_NAME) &&
           make_path(paths->lock, sizeof(paths->lock), root,
                     ALLOCATOR_LOCK_NAME) &&
           make_path(paths->temporary, sizeof(paths->temporary), root,
                     ALLOCATOR_TEMP_NAME);
}

static int parse_decimal_u32(const char *text, size_t length,
                             uint32_t *value_out) {
    uint64_t value = 0U;
    size_t i;

    if (text == NULL || value_out == NULL || length == 0U) {
        return 0;
    }
    for (i = 0U; i < length; ++i) {
        const unsigned char ch = (unsigned char)text[i];
        if (ch < (unsigned char)'0' || ch > (unsigned char)'9') {
            return 0;
        }
        value = value * UINT64_C(10) + (uint64_t)(ch - (unsigned char)'0');
        if (value > UINT32_MAX) {
            return 0;
        }
    }
    *value_out = (uint32_t)value;
    return 1;
}

static int parse_hex_u32(const char *text, size_t length, uint32_t *value_out) {
    uint32_t value = 0U;
    size_t i;

    if (text == NULL || value_out == NULL || length == 0U || length > 8U) {
        return 0;
    }
    for (i = 0U; i < length; ++i) {
        unsigned int digit;
        const unsigned char ch = (unsigned char)text[i];
        if (ch >= (unsigned char)'0' && ch <= (unsigned char)'9') {
            digit = (unsigned int)(ch - (unsigned char)'0');
        } else if (ch >= (unsigned char)'A' && ch <= (unsigned char)'F') {
            digit = (unsigned int)(ch - (unsigned char)'A') + 10U;
        } else if (ch >= (unsigned char)'a' && ch <= (unsigned char)'f') {
            digit = (unsigned int)(ch - (unsigned char)'a') + 10U;
        } else {
            return 0;
        }
        value = (value << 4) | (uint32_t)digit;
    }
    *value_out = value;
    return 1;
}

static int make_state_text(uint32_t high_water, char *out, size_t capacity,
                           size_t *length_out) {
    char body[ALLOCATOR_STATE_CAP];
    int body_length;
    int full_length;
    uint32_t checksum;

    body_length = snprintf(body, sizeof(body), "%s%u\n%010" PRIu32 "\n",
                           ALLOCATOR_MAGIC, ALLOCATOR_VERSION, high_water);
    if (body_length < 0 || (size_t)body_length >= sizeof(body)) {
        return 0;
    }
    checksum = crc32_bytes((const unsigned char *)body, (size_t)body_length);
    full_length = snprintf(out, capacity, "%s%08" PRIX32 "\n", body,
                           checksum);
    if (full_length < 0 || (size_t)full_length >= capacity) {
        return 0;
    }
    *length_out = (size_t)full_length;
    return 1;
}

static int parse_state_text(const char *text, size_t length,
                            uint32_t *high_water_out) {
    const size_t magic_length = sizeof(ALLOCATOR_MAGIC) - 1U;
    size_t position;
    size_t line_start;
    uint32_t version;
    uint32_t high_water;
    uint32_t checksum;
    char canonical[ALLOCATOR_STATE_CAP];
    size_t canonical_length;

    if (text == NULL || high_water_out == NULL || length >= ALLOCATOR_STATE_CAP ||
        length < magic_length || memcmp(text, ALLOCATOR_MAGIC, magic_length) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    position = magic_length;
    line_start = position;
    while (position < length && text[position] != '\n') {
        ++position;
    }
    if (position == length ||
        !parse_decimal_u32(text + line_start, position - line_start, &version)) {
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    if (version != ALLOCATOR_VERSION) {
        return MISSION_ID_ALLOCATOR_ERR_UNSUPPORTED_VERSION;
    }
    ++position;
    line_start = position;
    while (position < length && text[position] != '\n') {
        ++position;
    }
    if (position == length ||
        !parse_decimal_u32(text + line_start, position - line_start, &high_water)) {
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    ++position;
    line_start = position;
    while (position < length && text[position] != '\n') {
        ++position;
    }
    if (position != length - 1U || text[position] != '\n' ||
        !parse_hex_u32(text + line_start, position - line_start, &checksum) ||
        !make_state_text(high_water, canonical, sizeof(canonical),
                         &canonical_length) || canonical_length != length ||
        memcmp(canonical, text, length) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    if (checksum != crc32_bytes((const unsigned char *)text, line_start)) {
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    *high_water_out = high_water;
    return MISSION_ID_ALLOCATOR_OK;
}

/* Returns 1 for a canonical numeric mission suffix, 0 for other names, and
 * -1 for a numeric suffix that cannot be represented by the public ID type. */
static int parse_mission_directory_name(const char *name, uint32_t *id_out) {
    const char *digits;
    size_t i;

    if (name == NULL || strncmp(name, "mission_", 8U) != 0) {
        return 0;
    }
    digits = name + 8U;
    i = 0U;
    while (digits[i] >= '0' && digits[i] <= '9') {
        ++i;
    }
    if (i == 0U || digits[i] != '\0') {
        return 0;
    }
    return parse_decimal_u32(digits, i, id_out) ? 1 : -1;
}

static int scan_mission_directories(const char *root, int *has_mission_out,
                                    uint32_t *highest_id_out) {
#ifdef _WIN32
    char pattern[ALLOCATOR_PATH_CAP];
    WIN32_FIND_DATAA entry;
    HANDLE search;
    size_t root_length;
    int written;

    *has_mission_out = 0;
    *highest_id_out = 0U;
    root_length = strlen(root);
    written = snprintf(pattern, sizeof(pattern), "%s%smission_*", root,
                       (root_length > 0U && root[root_length - 1U] != '\\' &&
                        root[root_length - 1U] != '/') ? "\\" : "");
    if (written < 0 || (size_t)written >= sizeof(pattern)) {
        return MISSION_ID_ALLOCATOR_ERR_PATH_TOO_LONG;
    }
    search = FindFirstFileA(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_NOT_FOUND
                   ? MISSION_ID_ALLOCATOR_OK
                   : MISSION_ID_ALLOCATOR_ERR_IO;
    }
    do {
        uint32_t id = 0U;
        const int parsed = parse_mission_directory_name(entry.cFileName, &id);
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U && parsed != 0) {
            if (parsed < 0) {
                FindClose(search);
                return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
            }
            *has_mission_out = 1;
            if (id > *highest_id_out) {
                *highest_id_out = id;
            }
        }
    } while (FindNextFileA(search, &entry) != 0);
    FindClose(search);
    return MISSION_ID_ALLOCATOR_OK;
#else
    DIR *directory;
    struct dirent *entry;

    *has_mission_out = 0;
    *highest_id_out = 0U;
    directory = opendir(root);
    if (directory == NULL) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    while ((entry = readdir(directory)) != NULL) {
        uint32_t id = 0U;
        const int parsed = parse_mission_directory_name(entry->d_name, &id);
        if (parsed != 0) {
            char path[ALLOCATOR_PATH_CAP];
            struct stat status;
            if (parsed < 0) {
                (void)closedir(directory);
                return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
            }
            if (!make_path(path, sizeof(path), root, entry->d_name)) {
                (void)closedir(directory);
                return MISSION_ID_ALLOCATOR_ERR_PATH_TOO_LONG;
            }
            if (stat(path, &status) != 0) {
                (void)closedir(directory);
                return MISSION_ID_ALLOCATOR_ERR_IO;
            }
            if (S_ISDIR(status.st_mode)) {
                *has_mission_out = 1;
                if (id > *highest_id_out) {
                    *highest_id_out = id;
                }
            }
        }
    }
    if (closedir(directory) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    return MISSION_ID_ALLOCATOR_OK;
#endif
}

#ifdef _WIN32
static int file_exists(const char *path) {
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES;
}

static int read_state_file(const char *path, char *buffer, size_t capacity,
                           size_t *length_out, int *missing_out) {
    HANDLE file;
    LARGE_INTEGER size;
    DWORD bytes_read;

    *missing_out = 0;
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            *missing_out = 1;
            return MISSION_ID_ALLOCATOR_OK;
        }
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        (uint64_t)size.QuadPart >= (uint64_t)capacity ||
        !ReadFile(file, buffer, (DWORD)size.QuadPart, &bytes_read, NULL) ||
        bytes_read != (DWORD)size.QuadPart) {
        CloseHandle(file);
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    *length_out = (size_t)bytes_read;
    CloseHandle(file);
    return MISSION_ID_ALLOCATOR_OK;
}

static int lock_allocator(const char *path, HANDLE *handle_out,
                          OVERLAPPED *overlapped) {
    HANDLE handle = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        return MISSION_ID_ALLOCATOR_ERR_LOCK;
    }
    memset(overlapped, 0, sizeof(*overlapped));
    if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0U, 1U, 0U, overlapped)) {
        CloseHandle(handle);
        return MISSION_ID_ALLOCATOR_ERR_LOCK;
    }
    *handle_out = handle;
    return MISSION_ID_ALLOCATOR_OK;
}

static void unlock_allocator(HANDLE handle, OVERLAPPED *overlapped) {
    (void)UnlockFileEx(handle, 0U, 1U, 0U, overlapped);
    CloseHandle(handle);
}

static int write_state_atomic(const allocator_paths_t *paths, uint32_t value) {
    char state[ALLOCATOR_STATE_CAP];
    size_t length;
    size_t offset = 0U;
    HANDLE file;
    DWORD written;

    if (!make_state_text(value, state, sizeof(state), &length)) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    file = CreateFileA(paths->temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_EXISTS
                   ? MISSION_ID_ALLOCATOR_ERR_AMBIGUOUS_TEMPORARY
                   : MISSION_ID_ALLOCATOR_ERR_IO;
    }
    while (offset < length) {
        const DWORD request = (DWORD)(length - offset);
        if (!WriteFile(file, state + offset, request, &written, NULL) || written == 0U) {
            CloseHandle(file);
            return MISSION_ID_ALLOCATOR_ERR_IO;
        }
        offset += (size_t)written;
    }
    if (!FlushFileBuffers(file)) {
        CloseHandle(file);
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (!CloseHandle(file)) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (!MoveFileExA(paths->temporary, paths->state,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    return MISSION_ID_ALLOCATOR_OK;
}
#else
static int file_exists(const char *path) {
    return access(path, F_OK) == 0;
}

static int read_state_file(const char *path, char *buffer, size_t capacity,
                           size_t *length_out, int *missing_out) {
    int file;
    ssize_t count;
    struct stat status;

    *missing_out = 0;
    file = open(path, O_RDONLY);
    if (file < 0) {
        if (errno == ENOENT) {
            *missing_out = 1;
            return MISSION_ID_ALLOCATOR_OK;
        }
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (fstat(file, &status) != 0 || status.st_size < 0 ||
        (uint64_t)status.st_size >= (uint64_t)capacity) {
        (void)close(file);
        return MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
    }
    *length_out = 0U;
    while (*length_out < (size_t)status.st_size) {
        count = read(file, buffer + *length_out,
                     (size_t)status.st_size - *length_out);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            (void)close(file);
            return MISSION_ID_ALLOCATOR_ERR_IO;
        }
        *length_out += (size_t)count;
    }
    if (close(file) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    return MISSION_ID_ALLOCATOR_OK;
}

static int lock_allocator(const char *path, int *fd_out) {
    int fd = open(path, O_CREAT | O_RDWR, (mode_t)0600);
    if (fd < 0) {
        return MISSION_ID_ALLOCATOR_ERR_LOCK;
    }
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            (void)close(fd);
            return MISSION_ID_ALLOCATOR_ERR_LOCK;
        }
    }
    *fd_out = fd;
    return MISSION_ID_ALLOCATOR_OK;
}

static void unlock_allocator(int fd) {
    (void)flock(fd, LOCK_UN);
    (void)close(fd);
}

static int write_all(int fd, const char *data, size_t length) {
    size_t offset = 0U;
    while (offset < length) {
        const ssize_t count = write(fd, data + offset, length - offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return 0;
        }
        offset += (size_t)count;
    }
    return 1;
}

static int write_state_atomic(const allocator_paths_t *paths, uint32_t value,
                              const char *root) {
    char state[ALLOCATOR_STATE_CAP];
    size_t length;
    int fd;
    int directory_fd;

    if (!make_state_text(value, state, sizeof(state), &length)) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    fd = open(paths->temporary, O_WRONLY | O_CREAT | O_EXCL, (mode_t)0600);
    if (fd < 0) {
        return errno == EEXIST ? MISSION_ID_ALLOCATOR_ERR_AMBIGUOUS_TEMPORARY
                               : MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (!write_all(fd, state, length) || fsync(fd) != 0) {
        (void)close(fd);
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (close(fd) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (rename(paths->temporary, paths->state) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    directory_fd = open(root, O_RDONLY);
    if (directory_fd < 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (fsync(directory_fd) != 0) {
        (void)close(directory_fd);
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    if (close(directory_fd) != 0) {
        return MISSION_ID_ALLOCATOR_ERR_IO;
    }
    return MISSION_ID_ALLOCATOR_OK;
}
#endif

int mission_id_allocator_reserve(const char *root_directory,
                                 uint32_t *mission_id_out) {
    allocator_paths_t paths;
    char state_text[ALLOCATOR_STATE_CAP];
    size_t state_length = 0U;
    uint32_t high_water = 0U;
    uint32_t highest_mission_id = 0U;
    int missing = 0;
    int has_mission = 0;
    int result;

#ifdef _WIN32
    HANDLE lock_handle = INVALID_HANDLE_VALUE;
    OVERLAPPED lock_overlapped;
#else
    int lock_fd = -1;
    struct stat root_status;
#endif

    if (root_directory == NULL || mission_id_out == NULL || root_directory[0] == '\0') {
        return MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT;
    }
    if (!build_paths(&paths, root_directory)) {
        return MISSION_ID_ALLOCATOR_ERR_PATH_TOO_LONG;
    }
#ifdef _WIN32
    {
        const DWORD attributes = GetFileAttributesA(root_directory);
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
            return MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT;
        }
    }
    result = lock_allocator(paths.lock, &lock_handle, &lock_overlapped);
#else
    if (stat(root_directory, &root_status) != 0 || !S_ISDIR(root_status.st_mode)) {
        return MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT;
    }
    result = lock_allocator(paths.lock, &lock_fd);
#endif
    if (result != MISSION_ID_ALLOCATOR_OK) {
        return result;
    }

    if (file_exists(paths.temporary)) {
        result = MISSION_ID_ALLOCATOR_ERR_AMBIGUOUS_TEMPORARY;
        goto done;
    }
    result = read_state_file(paths.state, state_text, sizeof(state_text),
                             &state_length, &missing);
    if (result != MISSION_ID_ALLOCATOR_OK) {
        goto done;
    }
    if (missing) {
        result = scan_mission_directories(root_directory, &has_mission,
                                          &highest_mission_id);
        if (result != MISSION_ID_ALLOCATOR_OK) {
            goto done;
        }
        if (has_mission) {
            result = MISSION_ID_ALLOCATOR_ERR_STATE_MISSING_WITH_MISSIONS;
            goto done;
        }
        high_water = 0U;
    } else {
        result = parse_state_text(state_text, state_length, &high_water);
        if (result != MISSION_ID_ALLOCATOR_OK) {
            goto done;
        }
        result = scan_mission_directories(root_directory, &has_mission,
                                          &highest_mission_id);
        if (result != MISSION_ID_ALLOCATOR_OK) {
            goto done;
        }
        if (highest_mission_id > high_water) {
            result = MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE;
            goto done;
        }
    }
    if (high_water == UINT32_MAX) {
        result = MISSION_ID_ALLOCATOR_ERR_ID_EXHAUSTED;
        goto done;
    }
    ++high_water;
#ifdef _WIN32
    result = write_state_atomic(&paths, high_water);
#else
    result = write_state_atomic(&paths, high_water, root_directory);
#endif
    if (result == MISSION_ID_ALLOCATOR_OK) {
        *mission_id_out = high_water;
    }

done:
#ifdef _WIN32
    unlock_allocator(lock_handle, &lock_overlapped);
#else
    unlock_allocator(lock_fd);
#endif
    return result;
}
