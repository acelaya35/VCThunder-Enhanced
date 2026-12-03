/* ingest_pc.c -- importing the player's own PC Hydro Thunder (Hydro.fsd).
 * SPDX-License-Identifier: MIT.  Copyright (c) 2026 VCThunder contributors.
 *
 * The console tracks (bonus_tracks) are read from the PC release's archive.
 * The importer takes it the way it takes a CHD: the file dropped on the
 * exe, picked in the launcher, or named to `import`; or the PC install's
 * folder, which holds it. It checks the file is that archive, holding the
 * art archive and Catacomb's picture, and copies it to
 * <data_dir>\hydro_pc\Hydro.fsd, where bonus_tracks finds it when [paths]
 * pc_hydro_fsd is empty. The copy is the player's, in their own data
 * folder, as the imported arcade game is.
 */
#include "ingest.h"
#include "pc_fsd.h"

#include <stdio.h>
#include <string.h>

#define FSD_ENTRIES 0x800u
#define PC_DIR  L"hydro_pc"
#define PC_FILE L"Hydro.fsd"

static int file_exists(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* The archive's entries, and whether it is the one: "FSD", 2, and both the
 * art archive and Catacomb's picture in it. */
static int is_hydro_fsd(const wchar_t *path, uint64_t *size)
{
    static uint32_t ent[FSD_ENTRIES][4];
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    char magic[4];
    DWORD got = 0;
    LARGE_INTEGER sz;
    uint32_t want[2];
    int found[2] = { 0, 0 }, ok;
    unsigned i, k;

    if (h == INVALID_HANDLE_VALUE)
        return 0;
    ok = GetFileSizeEx(h, &sz) &&
         ReadFile(h, magic, 4, &got, NULL) && got == 4 &&
         !memcmp(magic, "FSD\x02", 4) &&
         ReadFile(h, ent, sizeof ent, &got, NULL) && got == sizeof ent;
    CloseHandle(h);
    if (!ok)
        return 0;
    want[0] = pc_fsd_hash("H:\\ART\\HT.R2");
    want[1] = pc_fsd_hash("H:\\DATA\\TEXTURES\\PIC_CATACOMB.EGF");
    for (i = 0; i < FSD_ENTRIES && ent[i][0]; i++)
        for (k = 0; k < 2; k++)
            found[k] |= ent[i][0] == want[k];
    *size = (uint64_t)sz.QuadPart;
    return found[0] && found[1];
}

int ingest_pc_hydro_source(const wchar_t *path, wchar_t fsd[MAX_PATH])
{
    DWORD a = GetFileAttributesW(path);
    uint64_t size;

    if (a == INVALID_FILE_ATTRIBUTES)
        return 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        if (_snwprintf(fsd, MAX_PATH, L"%ls\\%ls", path, PC_FILE) < 0 ||
            !file_exists(fsd))
            return 0;
    } else {
        wcsncpy(fsd, path, MAX_PATH - 1);
        fsd[MAX_PATH - 1] = 0;
    }
    return is_hydro_fsd(fsd, &size);
}

typedef struct {
    const ingest_ui_t *ui;
} copy_ctx_t;

static DWORD CALLBACK copy_progress(LARGE_INTEGER total, LARGE_INTEGER done,
                                   LARGE_INTEGER s1, LARGE_INTEGER s2,
                                   DWORD n, DWORD reason, HANDLE a, HANDLE b,
                                   LPVOID ctx)
{
    const ingest_ui_t *ui = ((copy_ctx_t *)ctx)->ui;

    (void)s1; (void)s2; (void)n; (void)reason; (void)a; (void)b;
    if (ui && ui->progress)
        ui->progress(ui->ctx, (uint64_t)done.QuadPart, (uint64_t)total.QuadPart);
    return ui && ui->cancel && *ui->cancel ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

static void say(const ingest_ui_t *ui, const char *line)
{
    if (ui && ui->say)
        ui->say(ui->ctx, line);
}

ingest_result_t ingest_pc_hydro(const wchar_t *fsd, const char *data_dir,
                                const ingest_ui_t *ui, ingest_ident_t *ident,
                                char *why, size_t whysz)
{
    wchar_t data[MAX_PATH], dir[MAX_PATH], dest[MAX_PATH], part[MAX_PATH];
    wchar_t w[MAX_PATH];
    uint64_t size, have = 0;
    copy_ctx_t ctx;
    BOOL cancel = FALSE;

    if (ident)
        memset(ident, 0, sizeof *ident);
    if (!is_hydro_fsd(fsd, &size)) {
        snprintf(why, whysz, "That is not the PC Hydro Thunder's Hydro.fsd.");
        return INGEST_NOT_A_GAME;
    }
    MultiByteToWideChar(CP_ACP, 0, data_dir, -1, w, MAX_PATH);
    if (!GetFullPathNameW(w, MAX_PATH, data, NULL))
        wcscpy(data, w);
    if (_snwprintf(dir, MAX_PATH, L"%ls\\%ls", data, PC_DIR) < 0 ||
        _snwprintf(dest, MAX_PATH, L"%ls\\%ls", dir, PC_FILE) < 0 ||
        _snwprintf(part, MAX_PATH, L"%ls.part", dest) < 0) {
        snprintf(why, whysz, "The data folder's path is too long.");
        return INGEST_FAILED;
    }
    /* The same file already there: nothing to do. */
    if (is_hydro_fsd(dest, &have) && have == size) {
        snprintf(why, whysz, "PC Hydro Thunder's Hydro.fsd is already "
                 "imported: Catacomb and Castle Von Dandy are ready (Bonus "
                 "tracks: Always).");
        return INGEST_ALREADY;
    }
    CreateDirectoryW(data, NULL);
    CreateDirectoryW(dir, NULL);
    {
        ULARGE_INTEGER avail;

        if (GetDiskFreeSpaceExW(dir, &avail, NULL, NULL) &&
            avail.QuadPart < size + (1u << 20)) {
            snprintf(why, whysz, "There is not room for Hydro.fsd (%llu MB) in "
                     "the data folder.", (unsigned long long)(size >> 20));
            return INGEST_NO_SPACE;
        }
    }
    say(ui, "Copying PC Hydro Thunder's Hydro.fsd...");
    ctx.ui = ui;
    if (!CopyFileExW(fsd, part, copy_progress, &ctx, &cancel, 0)) {
        DeleteFileW(part);
        if (ui && ui->cancel && *ui->cancel) {
            snprintf(why, whysz, "The import of Hydro.fsd was cancelled.");
            return INGEST_CANCELLED;
        }
        snprintf(why, whysz, "Hydro.fsd could not be copied to the data folder "
                 "(error %lu).", (unsigned long)GetLastError());
        return INGEST_NOT_WRITABLE;
    }
    if (!is_hydro_fsd(part, &have) || have != size ||
        !MoveFileExW(part, dest, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        snprintf(why, whysz, "The copy of Hydro.fsd did not verify.");
        return INGEST_FAILED;
    }
    snprintf(why, whysz, "Imported PC Hydro Thunder's Hydro.fsd: set Bonus "
             "tracks to Always to race Catacomb and Castle Von Dandy.");
    return INGEST_OK;
}
