// SPDX-License-Identifier: BSD-2-Clause-Patent
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winioctl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define DIGEST_BYTES 32
#define HASH_ROW (2 * DIGEST_BYTES + 1)
#define HASH_FILE L"BootB.sha256"
#define IMAGE_FILE L"boot_b.img"
#define EFI_FILE L"T70FirmwareUpdate.efi"
#define DIRECTORY L"EFI\\T70BootB"

static BOOL ReadHashes(CHAR hashes[2 * HASH_ROW])
{
    HANDLE file = CreateFileW(HASH_FILE, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD bytes;
    LARGE_INTEGER size;
    BOOL ok;

    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = GetFileSizeEx(file, &size) && size.QuadPart == 2 * HASH_ROW &&
         ReadFile(file, hashes, 2 * HASH_ROW, &bytes, NULL) && bytes == 2 * HASH_ROW;
    CloseHandle(file);
    if (!ok) return FALSE;
    for (unsigned row = 0; row < 2; ++row) {
        const CHAR *hash = hashes + row * HASH_ROW;
        for (unsigned i = 0; i < HASH_ROW - 1; ++i) {
            if ((hash[i] < '0' || hash[i] > '9') && (hash[i] < 'a' || hash[i] > 'f'))
                return FALSE;
        }
        if (hash[HASH_ROW - 1] != '\n') return FALSE;
    }
    return TRUE;
}

static BOOL HashFile(const WCHAR *path, UCHAR digest[DIGEST_BYTES], ULONGLONG *size)
{
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    UCHAR buffer[64 * 1024];
    DWORD bytes;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    BOOL ok = FALSE;

    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0 ||
        BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) < 0)
        goto done;
    *size = 0;
    do {
        if (!ReadFile(file, buffer, sizeof(buffer), &bytes, NULL) ||
            BCryptHashData(hash, buffer, bytes, 0) < 0)
            goto done;
        *size += bytes;
    } while (bytes != 0);
    ok = BCryptFinishHash(hash, digest, DIGEST_BYTES, 0) >= 0;

done:
    if (hash != NULL) BCryptDestroyHash(hash);
    if (algorithm != NULL) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return ok;
}

static BOOL CheckImage(const CHAR *expected, ULONGLONG *size)
{
    static const CHAR hex[] = "0123456789abcdef";
    UCHAR digest[DIGEST_BYTES];
    CHAR actual[2 * DIGEST_BYTES];

    if (!HashFile(IMAGE_FILE, digest, size) || *size < 12288 || *size > 64 * 1024 * 1024 ||
        *size % 4096 != 0) return FALSE;
    for (unsigned i = 0; i < DIGEST_BYTES; ++i) {
        actual[2 * i] = hex[digest[i] >> 4];
        actual[2 * i + 1] = hex[digest[i] & 15];
    }
    return memcmp(actual, expected, sizeof(actual)) == 0;
}

static BOOL MountSystemEsp(WCHAR letter, BOOL mount)
{
    WCHAR system[MAX_PATH];
    WCHAR command[2 * MAX_PATH];
    STARTUPINFOW startup = { 0 };
    PROCESS_INFORMATION process;
    DWORD code = ERROR_GEN_FAILURE;
    UINT length = GetSystemDirectoryW(system, ARRAYSIZE(system));

    startup.cb = sizeof(startup);
    if (length == 0 || length >= ARRAYSIZE(system) ||
        swprintf_s(command, ARRAYSIZE(command), L"\"%ls\\mountvol.exe\" %lc: /%lc",
                   system, letter, mount ? L'S' : L'D') < 0 ||
        !CreateProcessW(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
        return FALSE;

    if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code == 0;
}

static BOOL VolumeDiskNumber(WCHAR letter, DWORD *disk)
{
    WCHAR path[] = L"\\\\.\\X:";
    VOLUME_DISK_EXTENTS extents;
    DWORD bytes;
    HANDLE volume;
    BOOL ok;

    path[4] = letter;
    volume = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (volume == INVALID_HANDLE_VALUE) return FALSE;
    ok = DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0,
                         &extents, sizeof(extents), &bytes, NULL) &&
         bytes >= sizeof(extents) && extents.NumberOfDiskExtents == 1;
    CloseHandle(volume);
    if (ok) *disk = extents.Extents[0].DiskNumber;
    return ok;
}

static BOOL IsWindowsEsp(WCHAR letter)
{
    WCHAR windows[MAX_PATH];
    WCHAR bootFile[] = L"X:\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
    DWORD windowsDisk, espDisk;
    UINT length = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));

    bootFile[0] = letter;
    return length > 3 && length < ARRAYSIZE(windows) && windows[1] == L':' &&
           GetFileAttributesW(bootFile) != INVALID_FILE_ATTRIBUTES &&
           VolumeDiskNumber(windows[0], &windowsDisk) && VolumeDiskNumber(letter, &espDisk) &&
           windowsDisk == espDisk;
}

static BOOL CopyVerified(const WCHAR *name, const WCHAR *directory, const CHAR *expectedImage)
{
    WCHAR destination[MAX_PATH];
    UCHAR sourceDigest[DIGEST_BYTES], destinationDigest[DIGEST_BYTES];
    ULONGLONG sourceSize, destinationSize;
    HANDLE file;
    BOOL flushed;

    if (swprintf_s(destination, ARRAYSIZE(destination), L"%ls\\%ls", directory, name) < 0)
        return FALSE;
    if (expectedImage != NULL && !CheckImage(expectedImage, &sourceSize))
        return FALSE;
    if (!HashFile(name, sourceDigest, &sourceSize) ||
        !CopyFileW(name, destination, TRUE)) return FALSE;
    file = CreateFileW(destination, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    flushed = FlushFileBuffers(file);
    CloseHandle(file);
    return flushed && HashFile(destination, destinationDigest, &destinationSize) &&
           sourceSize == destinationSize && memcmp(sourceDigest, destinationDigest, DIGEST_BYTES) == 0;
}

static int StageUpdate(const CHAR *expectedImage, ULONGLONG imageBytes)
{
    DWORD drives = GetLogicalDrives();
    WCHAR letter;
    WCHAR root[] = L"X:\\";
    WCHAR folder[] = L"X:\\" DIRECTORY;
    ULARGE_INTEGER freeBytes;
    static const WCHAR *const files[] = { IMAGE_FILE, EFI_FILE, HASH_FILE };
    int result = 1;

    if (drives == 0) return result;
    for (letter = L'Z'; letter >= L'D' && (drives & (1UL << (letter - L'A'))) != 0; --letter) {}
    if (letter < L'D' || !MountSystemEsp(letter, TRUE)) {
        fwprintf(stderr, L"Could not mount the Windows EFI system partition.\n");
        return result;
    }

    root[0] = folder[0] = letter;
    if (!IsWindowsEsp(letter)) {
        fwprintf(stderr, L"Windows and its EFI system partition could not be matched on one disk.\n");
    } else if (!GetDiskFreeSpaceExW(root, &freeBytes, NULL, NULL) ||
               freeBytes.QuadPart < 2 * imageBytes + 2 * 1024 * 1024) {
        fwprintf(stderr, L"The EFI system partition lacks room for the update and backup.\n");
    } else if (!CreateDirectoryW(folder, NULL)) {
        fwprintf(stderr, L"Could not create EFI\\T70BootB. Move aside any previous update folder after saving its backup.\n");
    } else {
        for (unsigned i = 0; i < ARRAYSIZE(files); ++i) {
            wprintf(L"Copying and verifying %ls...\n", files[i]);
            if (!CopyVerified(files[i], folder, i == 0 ? expectedImage : NULL)) {
                fwprintf(stderr, L"The copy or verification failed.\n");
                goto clean;
            }
        }
        result = 0;
        goto finish;

clean:
        for (unsigned i = 0; i < ARRAYSIZE(files); ++i) {
            WCHAR path[MAX_PATH];
            if (swprintf_s(path, ARRAYSIZE(path), L"%ls\\%ls", folder, files[i]) >= 0)
                DeleteFileW(path);
        }
        RemoveDirectoryW(folder);
    }

finish:
    if (!MountSystemEsp(letter, FALSE))
        fwprintf(stderr, L"Windows could not remove the temporary EFI drive letter %lc:.\n", letter);
    return result;
}

int wmain(int argc, WCHAR **argv)
{
    WCHAR self[MAX_PATH];
    WCHAR *name;
    SYSTEM_INFO system;
    CHAR hashes[2 * HASH_ROW];
    ULONGLONG imageBytes;
    int result = 1;
    BOOL check = argc == 2 && wcscmp(argv[1], L"/check") == 0;
    BOOL elevated = argc == 2 && wcscmp(argv[1], L"/elevated") == 0;
    DWORD length = GetModuleFileNameW(NULL, self, ARRAYSIZE(self));

    if (length == 0 || length >= ARRAYSIZE(self) || (name = wcsrchr(self, L'\\')) == NULL)
        return 1;
    *name = L'\0';
    if (!SetCurrentDirectoryW(self)) return 1;
    *name = L'\\';

    GetNativeSystemInfo(&system);
    fputws(L"T70 Pro Firmware Update\n\n", stdout);
    if (system.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_ARM64 ||
        !ReadHashes(hashes) || !CheckImage(hashes + HASH_ROW, &imageBytes) ||
        GetFileAttributesW(EFI_FILE) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"The ARM64 update files are missing or the image checksum differs. Extract the whole ZIP first.\n");
        goto done;
    }
    wprintf(L"Firmware image verified (%llu bytes).\n", imageBytes);
    if (check) return 0;
    if (!IsUserAnAdmin()) {
        INT_PTR launch;
        if (elevated) goto done;
        launch = (INT_PTR)ShellExecuteW(NULL, L"runas", self, L"/elevated", NULL, SW_SHOWNORMAL);
        if (launch > 32) return 0;
        fwprintf(stderr, L"Windows did not grant administrator access.\n");
        goto done;
    }

    result = StageUpdate(hashes + HASH_ROW, imageBytes);
    if (result == 0) {
        fputws(L"\nUpdate staged. Restart into UEFI, then open:\n"
               L"  \\EFI\\T70BootB\\T70FirmwareUpdate.efi\n"
               L"Confirm the update on the tablet when the verification screen is ready.\n", stdout);
    }

done:
    if (!check) {
        fputws(L"\nPress Enter to close.\n", stdout);
        (void)getwchar();
    }
    return result;
}
