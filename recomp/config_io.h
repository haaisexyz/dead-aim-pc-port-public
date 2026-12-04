#pragma once
#include <windows.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

// These helpers only write the port's settings file. Memory-card I/O is independent.
static int config_read_for_update(const char* path, char* data, size_t capacity)
{
    FILE* file = fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT) {
            data[0] = '\0';
            return 1;
        }
        fprintf(stderr, "[config] Cannot read settings for update (errno %d)\n", errno);
        return 0;
    }
    const size_t length = fread(data, 1, capacity - 1, file);
    const int complete = fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!complete || memchr(data, '\0', length)) {
        fprintf(stderr, "[config] Cannot update incomplete or invalid settings\n");
        return 0;
    }
    data[length] = '\0';
    return 1;
}

static int config_write_atomic(const char* path, const char* data, DWORD length)
{
    static LONG serial;
    char temporary[MAX_PATH * 2 + 40];
    const int count = snprintf(temporary, sizeof temporary, "%s.%lu.%ld.tmp", path,
                               (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&serial));
    if (count < 0 || (size_t)count >= sizeof temporary) return 0;
    HANDLE file = CreateFileA(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "[config] Cannot stage settings (error %lu)\n", (unsigned long)GetLastError());
        return 0;
    }
    DWORD written = 0;
    DWORD error = ERROR_SUCCESS;
    if (!WriteFile(file, data, length, &written, NULL)) error = GetLastError();
    else if (written != length) error = ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(file)) error = GetLastError();
    if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError();
    if (error == ERROR_SUCCESS) {
        if (MoveFileExA(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 1;
        error = GetLastError();
    }
    DeleteFileA(temporary);
    fprintf(stderr, "[config] Cannot replace settings (error %lu)\n", (unsigned long)error);
    return 0;
}
