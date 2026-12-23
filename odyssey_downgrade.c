/*
 * main.c
 *
 * Copyright (c) 2020, DarkMatterCore <pabloacurielz@gmail.com>.
 *
 * This file is part of nxdumptool (https://github.com/DarkMatterCore/nxdumptool).
 *
 * nxdumptool is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * nxdumptool is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <core/nxdt_utils.h>
#include <core/bktr.h>
#include <core/gamecard.h>
#include <core/usb.h>
#include <core/title.h>
#include <core/pfs.h>
#include <core/romfs.h>
#include <mbedtls/sha256.h>

#define RESET   "\033[0m"
#define BLACK   "\033[30m"      /* Black */
#define RED     "\033[31m"      /* Red */
#define GREEN   "\033[32m"      /* Green */
#define YELLOW  "\033[33m"      /* Yellow */
#define BLUE    "\033[34m"      /* Blue */
#define MAGENTA "\033[35m"      /* Magenta */
#define CYAN    "\033[36m"      /* Cyan */
#define WHITE   "\033[37m"      /* White */
#define BOLDBLACK   "\033[1m\033[30m"      /* Bold Black */
#define BOLDRED     "\033[1m\033[31m"      /* Bold Red */
#define BOLDGREEN   "\033[1m\033[32m"      /* Bold Green */
#define BOLDYELLOW  "\033[1m\033[33m"      /* Bold Yellow */
#define BOLDBLUE    "\033[1m\033[34m"      /* Bold Blue */
#define BOLDMAGENTA "\033[1m\033[35m"      /* Bold Magenta */
#define BOLDCYAN    "\033[1m\033[36m"      /* Bold Cyan */
#define BOLDWHITE   "\033[1m\033[37m"      /* Bold White */

#define BLOCK_SIZE  USB_TRANSFER_BUFFER_SIZE
#define R_PATH_EXISTS (0x402)
#define R_PATH_DOESNT_EXIST (0x202)

bool g_borealisInitialized = false;

static PadState g_padState = {0};

static Mutex g_fileMutex = 0;
static CondVar g_readCondvar = 0, g_writeCondvar = 0;

typedef struct SlimRomFs SlimRomFs;

typedef struct
{
    FILE *fd;
    NcaFsSectionContext* section_ctx;

    void *data;
    size_t data_size;
    size_t data_written;

    size_t total_offset;
    size_t total_size;

    bool read_error;
    bool write_error;
    bool transfer_cancelled;
    bool mode;

    const SlimRomFs *slim; // set if a romfs.bin is being written to be smaller
} ThreadSharedData;

static void utilsScanPads(void)
{
    padUpdate(&g_padState);
}

static u64 utilsGetButtonsDown(void)
{
    return padGetButtonsDown(&g_padState);
}

static u64 utilsGetButtonsHeld(void)
{
    return padGetButtons(&g_padState);
}

static void utilsWaitForButtonPress(u64 flag)
{
    /* Don't consider stick movement as button inputs. */
    if (!flag) flag = ~(HidNpadButton_StickLLeft | HidNpadButton_StickLRight | HidNpadButton_StickLUp | HidNpadButton_StickLDown | HidNpadButton_StickRLeft | HidNpadButton_StickRRight | \
                        HidNpadButton_StickRUp | HidNpadButton_StickRDown);

    while(appletMainLoop())
    {
        utilsScanPads();
        if (utilsGetButtonsDown() & flag) break;
    }
}

static void consolePrint(const char *text, ...)
{
    va_list v;
    va_start(v, text);
    vfprintf(stdout, text, v);
    va_end(v);
    fflush(stdout);
    consoleUpdate(NULL);
}

static const char sdmc_prefix[] = "sdmc:";
static const size_t sdmc_prefix_length = sizeof(sdmc_prefix) - 1;
static const char romfs_path[] = "sdmc:/atmosphere/contents/0100000000010000/romfs.bin";
static const char exefs_path[] = "sdmc:/atmosphere/contents/0100000000010000/exefs.nsp";
static const char patch_path[] = "sdmc:/atmosphere/exefs_patches/odyssey_100_downgrade/3CA12DFAAF9C82DA064D1698DF79CDA1.ips";

static const u8 patch_data[] = {
  0x49, 0x50, 0x53, 0x33, 0x32, // "IPS32"
  0x00, 0x53, 0x70, 0x44, 0x00, 0x04, // code 0x536F44, 4 bytes
  0x3F, 0xEA, 0x1A, 0x94,
  0x00, 0x53, 0x70, 0x68, 0x00, 0x04, // code 0x536F68, 4 bytes
  0x06, 0x00, 0x00, 0x14,
  0x00, 0xBF, 0x19, 0x40, 0x00, 0x40, // code 0xBF1840, 64 bytes
  0xC1, 0x00, 0x80, 0x52,
  0xC2, 0xFF, 0x8F, 0x12,
  0xE3, 0x03, 0x1F, 0xAA,
  0x21, 0x05, 0x00, 0xD4,
  0xF3, 0x03, 0x01, 0xAA,
  0xE1, 0x00, 0x80, 0x52,
  0xC2, 0xFF, 0x8F, 0x12,
  0xE3, 0x03, 0x1F, 0xAA,
  0x21, 0x05, 0x00, 0xD4,
  0x60, 0x02, 0x01, 0xCB,
  0x00, 0x00, 0x50, 0xD1,
  0x00, 0xA8, 0x6B, 0x92,
  0x09, 0x60, 0xB8, 0x52,
  0x1F, 0x00, 0x09, 0xEB,
  0x00, 0x30, 0x89, 0x9A,
  0xC0, 0x03, 0x5F, 0xD6,
  0x45, 0x45, 0x4F, 0x46 // "EEOF"
};

static const size_t patch_data_size = sizeof(patch_data);

/*
 * Removes a file from the SD card no matter how it was created:
 *  FAT32: big files are ConcatenationFiles (a directory with the archive bit set).
 *  exFAT / small files: regular files.
 */
static int write_patch(void)
{
    FsFileSystem *fs = utilsGetSdCardFileSystemObject();
    int r = fsFsCreateFile(fs, patch_path + sdmc_prefix_length, patch_data_size, 0);
    if (R_FAILED(r) && r != R_PATH_EXISTS) return r;

    FsFile f;
    r = fsFsOpenFile(fs, patch_path + sdmc_prefix_length, FsOpenMode_Write, &f);
    if (R_FAILED(r)) return r;

    // If an older patch is on the SD card may be smaller, so resize it first
    r = fsFileSetSize(&f, patch_data_size);
    if (R_FAILED(r)) { fsFileClose(&f); return r; }

    r = fsFileWrite(&f, 0, patch_data, patch_data_size, FsWriteOption_Flush);
    fsFileClose(&f);
    utilsCommitSdCardFileSystemChanges();
    return r;
}

static int remove_sd_file_any(const char *path)
{
    FsFileSystem *fs = utilsGetSdCardFileSystemObject();

    // Handles ConcatenationFiles if the path doesn't exist or is a regular file
    utilsRemoveConcatenationFile(path);

    // Handles regular files
    int r = fsFsDeleteFile(fs, path + sdmc_prefix_length);
    if (R_FAILED(r) && r != R_PATH_DOESNT_EXIST) {
        // checks for any leftover files just in case
        int r2 = fsFsDeleteDirectoryRecursively(fs, path + sdmc_prefix_length);
        if (R_SUCCEEDED(r2)) r = 0; } \
    else
    if (r == R_PATH_DOESNT_EXIST) {
        r = 0; }
    utilsCommitSdCardFileSystemChanges();
    return r;
}

/*
 * Atmosphere merges romfs.bin how game would normally use (base + installed update)
 * So romfs.bin only needs the files the update changed or removed
*/
#define SLIM_BODY_OFFSET    (0x200)
#define SLIM_FILE_ALIGNMENT (0x10)

typedef struct
{
    u64 dst;    // offset inside of the new romfs.bin
    u64 src;    // offset inside of the base game's romfs
    u64 size;
} SlimExtent;

struct SlimRomFs
{
    RomFileSystemInformation header;
    SlimExtent *extents;
    u32 extent_count;
    u8 *tables;
    u64 tables_offset;
    u64 tables_size;
    u64 total_size;
    u32 file_count;
};

typedef struct
{
    u64 offset;
    u64 size;
    u32 entry_offset;
} SlimFile;

static void slim_romfs_free(SlimRomFs *slim)
{
    free(slim->extents);
    free(slim->tables);
    memset(slim, 0, sizeof(*slim));
}

static u64 slim_file_entry_size(const RomFileSystemFileEntry *entry)
{
    return ALIGN_UP(sizeof(RomFileSystemFileEntry) + (u64)entry->name_length, ROMFS_TABLE_ENTRY_ALIGNMENT);
}

static int slim_file_compare(const void *a, const void *b)
{
    const SlimFile *f1 = (const SlimFile*)a, *f2 = (const SlimFile*)b;
    if (f1->offset != f2->offset) return (f1->offset < f2->offset ? -1 : 1);
    // Empty files can share an offset with the file that comes after them
    if (f1->size != f2->size) return (f1->size < f2->size ? -1 : 1);
    return (f1->entry_offset < f2->entry_offset ? -1 : (f1->entry_offset > f2->entry_offset));
}

// Same hash the romfs uses for its lookup tables.
static u32 slim_name_hash(u32 parent_offset, const char *name, u32 name_length)
{
    u32 hash = parent_offset ^ 123456789;
    for (u32 i = 0; i < name_length; i++) hash = ((hash >> 5) | (hash << 27)) ^ (u8)name[i];
    return hash;
}

static u32 slim_bucket_count(u32 entries)
{
    if (entries < 3) return 3;
    if (entries < 19) return (entries | 1);
    while (!(entries % 2) || !(entries % 3) || !(entries % 5) || !(entries % 7) || !(entries % 11) || !(entries % 13) || !(entries % 17)) entries++;
    return entries;
}

/*
 * Returns true only if every byte of the updated romfs block comes from the exact same place in the base game.
 * The update's indirect table tells where each block is stored, so no file data has to be read or compared.
 */
static bool slim_is_same_block(const BucketTreeContext *indirect, u64 patch_offset, u64 base_offset, u64 size)
{
    const BucketTreeTable *table = indirect->storage_table;
    const u64 end = (patch_offset + size);
    u32 lo = 0, hi = indirect->entry_set_count;

    if (!hi || patch_offset < indirect->start_offset || end > indirect->end_offset) return false;
    while ((hi - lo) > 1)
    {
        u32 mid = lo + ((hi - lo) / 2);
        if (table->entry_nodes[mid].indirect_entries[0].virtual_offset <= patch_offset) lo = mid; else hi = mid;
    }

    u64 cur = patch_offset;
    for (u32 n = lo; n < indirect->entry_set_count && cur < end; n++)
    {
        const BucketTreeEntryNode *node = &(table->entry_nodes[n]);
        for (u32 i = 0; i < node->header.count && cur < end; i++)
        {
            const BucketTreeIndirectStorageEntry *entry = &(node->indirect_entries[i]);
            u64 entry_end = ((i + 1) < node->header.count ? node->indirect_entries[i + 1].virtual_offset : node->header.offset);
            if (entry_end <= cur) continue;
            if (entry->virtual_offset > cur || entry->storage_index != BucketTreeIndirectStorageIndex_Original) return false;
            if ((entry->physical_offset + (cur - entry->virtual_offset)) != (base_offset + (cur - patch_offset))) return false;
            cur = entry_end;
        }
    }
    return (cur >= end);
}

// Returns true if the installed update doesn't have the same copy of this file.
static bool slim_is_file_needed(const RomFileSystemContext *base, const RomFileSystemContext *patched, const RomFileSystemFileEntry *entry, const char *path)
{
    const RomFileSystemFileEntry *new_entry = romfsGetFileEntryByPath(patched, path);
    if (!new_entry || new_entry->size != entry->size) return true;
    if (!entry->size) return false;

    return !slim_is_same_block(patched->storage_ctx[1].indirect_storage, patched->offset + patched->body_offset + new_entry->offset, \
                               base->offset + base->body_offset + entry->offset, entry->size);
}

// 'base' is the romfs of the base game, 'patched' is the same romfs with the installed update on top.
static bool slim_romfs_build(SlimRomFs *out, const RomFileSystemContext *base, const RomFileSystemContext *patched)
{
    bool success = false;
    SlimFile *files = NULL;
    u32 *new_offsets = NULL;
    char *path = NULL;
    u32 entry_count = 0, file_count = 0;

    memset(out, 0, sizeof(*out));

    // This checks only the plain updates
    const NcaStorageContext *patch_storage = &(patched->storage_ctx[1]);
    if (!patched->is_patch || patch_storage->base_storage_type != NcaStorageBaseStorageType_Indirect || !patch_storage->indirect_storage || \
        patch_storage->indirect_storage->node_size != BKTR_NODE_SIZE || base->storage_ctx[0].base_storage_type != NcaStorageBaseStorageType_Regular || \
        base->header.cur_format.header_size != ROMFS_HEADER_SIZE) return false;

    for (u64 pos = 0; pos < base->file_table_size; entry_count++)
    {
        const RomFileSystemFileEntry *entry = romfsGetFileEntryByOffset(base, pos);
        if (!entry) return false;
        pos += slim_file_entry_size(entry);
        if (pos > base->file_table_size) return false;
    }

    files = calloc(entry_count, sizeof(SlimFile));
    new_offsets = malloc(base->file_table_size);
    path = malloc(FS_MAX_PATH);
    if (!files || !new_offsets || !path) goto end;
    memset(new_offsets, 0xFF, base->file_table_size);

    u64 file_table_size = 0;
    for (u64 pos = 0; pos < base->file_table_size;)
    {
        const RomFileSystemFileEntry *entry = romfsGetFileEntryByOffset(base, pos);

        if (!romfsGeneratePathFromFileEntry(base, entry, path, FS_MAX_PATH, RomFileSystemPathIllegalCharReplaceType_None)) goto end;

        if (slim_is_file_needed(base, patched, entry, path))
        {
            files[file_count++] = (SlimFile){ .offset = entry->offset, .size = entry->size, .entry_offset = (u32)pos };
            new_offsets[pos / 4] = (u32)file_table_size;
            file_table_size += slim_file_entry_size(entry);
        }

        pos += slim_file_entry_size(entry);
    }

    if (!file_count) goto end;

    qsort(files, file_count, sizeof(SlimFile), slim_file_compare);

    // Directories are kept as they are, so their lookup table stays valid.
    const u32 bucket_count = slim_bucket_count(file_count);
    const u64 file_bucket_size = (bucket_count * sizeof(u32));
    out->tables_size = (base->dir_bucket_size + base->dir_table_size + file_bucket_size + file_table_size);
    out->tables = calloc(1, out->tables_size);
    out->extents = calloc(file_count, sizeof(SlimExtent));
    if (!out->tables || !out->extents) goto end;
    u8 *dir_table = (out->tables + base->dir_bucket_size);
    u32 *file_bucket = (u32*)(dir_table + base->dir_table_size);
    u8 *file_table = ((u8*)file_bucket + file_bucket_size);
    memcpy(out->tables, base->dir_bucket, base->dir_bucket_size);
    memcpy(dir_table, base->dir_table, base->dir_table_size);
    memset(file_bucket, 0xFF, file_bucket_size);

    // Place the file data and create the file entries
    u64 body_size = 0;
    for (u32 i = 0; i < file_count; i++)
    {
        const RomFileSystemFileEntry *entry = romfsGetFileEntryByOffset(base, files[i].entry_offset);
        const u32 new_offset = new_offsets[files[i].entry_offset / 4];
        RomFileSystemFileEntry *new_entry = (RomFileSystemFileEntry*)(file_table + new_offset);

        body_size = ALIGN_UP(body_size, SLIM_FILE_ALIGNMENT);

        memcpy(new_entry, entry, sizeof(RomFileSystemFileEntry) + entry->name_length);
        new_entry->offset = body_size;

        u32 *bucket = &(file_bucket[slim_name_hash(entry->parent_offset, entry->name, entry->name_length) % bucket_count]);
        new_entry->bucket_offset = *bucket;
        *bucket = new_offset;

        if (entry->size)
        {
            SlimExtent cur = { .dst = SLIM_BODY_OFFSET + body_size, .src = base->body_offset + entry->offset, .size = entry->size };
            SlimExtent *prev = (out->extent_count ? &(out->extents[out->extent_count - 1]) : NULL);

            // Files that were next to each other in the game are read in one go
            if (prev && (cur.src - prev->src) == (cur.dst - prev->dst)) {
                prev->size = (cur.dst + cur.size - prev->dst);
            } else {
                out->extents[out->extent_count++] = cur;
            }
        }

        body_size += entry->size;
    }

    // Relink the list of files inside of each directory
    for (u64 pos = 0; pos < base->dir_table_size;)
    {
        RomFileSystemDirectoryEntry *dir = (RomFileSystemDirectoryEntry*)(dir_table + pos);
        u32 old_offset = dir->file_offset;
        u32 *link = &(dir->file_offset);

        while (old_offset != ROMFS_VOID_ENTRY)
        {
            const RomFileSystemFileEntry *entry = romfsGetFileEntryByOffset(base, old_offset);
            if (!entry) goto end;

            const u32 new_offset = new_offsets[old_offset / 4];
            if (new_offset != ROMFS_VOID_ENTRY)
            {
                *link = new_offset;
                link = &(((RomFileSystemFileEntry*)(file_table + new_offset))->next_offset);
            }
            old_offset = entry->next_offset;
        }
        *link = ROMFS_VOID_ENTRY;

        pos += ALIGN_UP(sizeof(RomFileSystemDirectoryEntry) + (u64)dir->name_length, ROMFS_TABLE_ENTRY_ALIGNMENT);
    }

    out->tables_offset = ALIGN_UP(SLIM_BODY_OFFSET + body_size, SLIM_FILE_ALIGNMENT);
    out->total_size = (out->tables_offset + out->tables_size);
    out->file_count = file_count;
    out->header.header_size = ROMFS_HEADER_SIZE;
    out->header.directory_bucket_offset = out->tables_offset;
    out->header.directory_bucket_size = base->dir_bucket_size;
    out->header.directory_entry_offset = (out->header.directory_bucket_offset + base->dir_bucket_size);
    out->header.directory_entry_size = base->dir_table_size;
    out->header.file_bucket_offset = (out->header.directory_entry_offset + base->dir_table_size);
    out->header.file_bucket_size = file_bucket_size;
    out->header.file_entry_offset = (out->header.file_bucket_offset + file_bucket_size);
    out->header.file_entry_size = file_table_size;
    out->header.body_offset = SLIM_BODY_OFFSET;
    success = true;

end:
    free(files);
    free(new_offsets);
    free(path);
    if (!success) slim_romfs_free(out);

    return success;
}

// Copies the part of [src_offset, src_offset + src_size) that is inside of the requested block.
static void slim_copy_overlap(u8 *buf, u64 offset, u64 size, const void *src, u64 src_offset, u64 src_size)
{
    u64 start = (offset > src_offset ? offset : src_offset);
    u64 end = ((offset + size) < (src_offset + src_size) ? (offset + size) : (src_offset + src_size));
    if (start < end) memcpy(buf + (start - offset), (const u8*)src + (start - src_offset), end - start);
}

// Reads a block of the slim romfs.bin as if it already existed.
static bool slim_romfs_read(const SlimRomFs *slim, NcaFsSectionContext *section_ctx, u64 romfs_offset, u8 *buf, u64 size, u64 offset)
{
    memset(buf, 0, size);
    slim_copy_overlap(buf, offset, size, &(slim->header), 0, sizeof(slim->header));
    slim_copy_overlap(buf, offset, size, slim->tables, slim->tables_offset, slim->tables_size);

    for (u32 i = 0; i < slim->extent_count; i++)
    {
        const SlimExtent *ext = &(slim->extents[i]);
        if ((ext->dst + ext->size) <= offset) continue;
        if (ext->dst >= (offset + size)) break;

        u64 start = (offset > ext->dst ? offset : ext->dst);
        u64 end = ((offset + size) < (ext->dst + ext->size) ? (offset + size) : (ext->dst + ext->size));
        if (!ncaReadFsSection(section_ctx, buf + (start - offset), end - start, romfs_offset + ext->src + (start - ext->dst))) return false;
    }

    return true;
}

// Newest installed update, which is the one the console uses.
static TitleInfo *get_newest_patch(TitleInfo *patch_info)
{
    TitleInfo *newest = patch_info;
    if (!patch_info) return NULL;
    for (TitleInfo *cur = patch_info->previous; cur; cur = cur->previous) if (cur->version.value > newest->version.value) newest = cur;
    for (TitleInfo *cur = patch_info->next; cur; cur = cur->next) if (cur->version.value > newest->version.value) newest = cur;

    return newest;
}

// Prepares to make a smaller romfs.bin. If this fails then the full romfs.bin is used instead as a backup.
static bool prepare_slim_romfs(SlimRomFs *slim, const RomFileSystemContext *base_romfs_ctx, NcaContext *base_nca_ctx, TitleInfo *patch_info, u8 program_id_offset)
{
    bool success = false;
    NcaContext *patch_nca_ctx = NULL;
    RomFileSystemContext patched_romfs_ctx = {0};

    patch_info = get_newest_patch(patch_info);
    if (!patch_info)
    {
        consolePrint("no update installed\n");
        return false;
    }

    consolePrint("comparing with the installed update...\n");

    patch_nca_ctx = calloc(1, sizeof(NcaContext));
    if (!patch_nca_ctx) goto end;

    if (!ncaInitializeContext(
      patch_nca_ctx,
      patch_info->storage_id,
      (patch_info->storage_id == NcmStorageId_GameCard ? HashFileSystemPartitionType_Secure : 0),
      &(patch_info->meta_key),
      titleGetContentInfoByTypeAndIdOffset(patch_info, NcmContentType_Program, program_id_offset),
      NULL
    )) goto end;

    if (!romfsInitializeContext(&patched_romfs_ctx, &(base_nca_ctx->fs_ctx[1]), &(patch_nca_ctx->fs_ctx[1]))) goto end;

    success = slim_romfs_build(slim, base_romfs_ctx, &patched_romfs_ctx);

end:
    romfsFreeContext(&patched_romfs_ctx);
    free(patch_nca_ctx);

    return success;
}

static void read_thread_func(void *arg)
{
    ThreadSharedData *shared_data = (ThreadSharedData*)arg;
    u8 *buf = NULL;
    const char *path = NULL;

    if (!shared_data || !shared_data->data || !shared_data->total_size || (!shared_data->section_ctx))
    {
        if (shared_data) shared_data->read_error = true;
        goto end;
    }

    buf = malloc(BLOCK_SIZE);
    if (!buf)
    {
        shared_data->read_error = true;
        goto end;
    }

    path = shared_data->mode ? exefs_path : romfs_path;

    // Use the ConcatenationFile if the file is bigger than the FAT32 limit
    // exFAT the file system driver doesn't need it, and on FAT32 it is required
    if (shared_data->total_size > FAT32_FILESIZE_LIMIT)
    {
        // Make sure there are no leftover files from a previous attempt
        remove_sd_file_any(path);

        if (!utilsCreateConcatenationFile(path))
        {
            consolePrint("create concatenation file failed\n");
            consolePrint(BOLDYELLOW "If this problem keeps persisting\n" RESET);
            consolePrint(BOLDYELLOW "Use Fix Archive Bit in Hekate and try again\n" RESET);
            shared_data->read_error = true;
            condvarWakeAll(&g_writeCondvar);
            goto cleanup;
        }
    } else {
        // Small file: make sure don't write over a leftover directory/file
        remove_sd_file_any(path);
    }

    /* Open file */
    shared_data->read_error = ((shared_data->fd = fopen(path, "wb")) == NULL);
    if (shared_data->read_error)
    {
        consolePrint("failed to open output file\n");
        condvarWakeAll(&g_writeCondvar);
        goto cleanup;
    }

    // Unbuffered writes + preallocation 
    setvbuf(shared_data->fd, NULL, _IONBF, 0);
    ftruncate(fileno(shared_data->fd), (off_t)shared_data->total_size);

    for(u64 offset = 0, blksize = BLOCK_SIZE; offset < shared_data->total_size; offset += blksize)
    {
        if ((shared_data->total_size - offset) < blksize) blksize = (shared_data->total_size - offset);

        // Check if the transfer has been cancelled by the user
        if (shared_data->transfer_cancelled)
        {
            condvarWakeAll(&g_writeCondvar);
            break;
        }

        // Read current file
        if (shared_data->slim) {
            shared_data->read_error = !slim_romfs_read(shared_data->slim, shared_data->section_ctx, shared_data->total_offset, buf, blksize, offset);
        } else {
            shared_data->read_error = !ncaReadFsSection(shared_data->section_ctx, buf, blksize, offset + shared_data->total_offset);
        }
        if (shared_data->read_error)
        {
            condvarWakeAll(&g_writeCondvar);
            break;
        }
        mutexLock(&g_fileMutex);

        if (shared_data->data_size && !shared_data->write_error) condvarWait(&g_readCondvar, &g_fileMutex);
        if (shared_data->write_error)
        {
            mutexUnlock(&g_fileMutex);
            break;
        }

        // Copy file data chunk to the buffer
        memcpy(shared_data->data, buf, blksize);
        shared_data->data_size = blksize;
        mutexUnlock(&g_fileMutex);
        condvarWakeAll(&g_writeCondvar);
    }

    // Wait until the previous file data chunk has been written
    mutexLock(&g_fileMutex);
    if (shared_data->data_size && !shared_data->write_error && !shared_data->transfer_cancelled) condvarWait(&g_readCondvar, &g_fileMutex);
    mutexUnlock(&g_fileMutex);
cleanup:
    free(buf);

end:
    threadExit();
}

static void write_thread_func(void *arg)
{
    ThreadSharedData *shared_data = (ThreadSharedData*)arg;
    if (!shared_data || !shared_data->data)
    {
        if (shared_data) shared_data->write_error = true;
        goto end;
    }

    while(shared_data->data_written < shared_data->total_size)
    {
        /* Wait until the current file data chunk has been read */
        mutexLock(&g_fileMutex);

        if (!shared_data->data_size && !shared_data->read_error) condvarWait(&g_writeCondvar, &g_fileMutex);

        if (shared_data->read_error || shared_data->transfer_cancelled || !shared_data->fd)
        {
            mutexUnlock(&g_fileMutex);
            shared_data->data_size = 0;
            condvarWakeAll(&g_readCondvar);
            break;
        }

        /* Write current file data chunk */
        shared_data->write_error = (fwrite(shared_data->data, 1, shared_data->data_size, shared_data->fd) != shared_data->data_size);
        if (!shared_data->write_error)
        {
            shared_data->data_written += shared_data->data_size;
            shared_data->data_size = 0;
        }

        /* Wake up the read thread to continue reading data */
        mutexUnlock(&g_fileMutex);
        condvarWakeAll(&g_readCondvar);

        if (shared_data->write_error) break;
    }

end:
    threadExit();
}

u8 get_program_id_offset(TitleInfo *info, u32 program_count)
{
    return 0;
}

// Prints a size in both MB and GB
static void print_size(const char *label, u64 size)
{
    consolePrint("%s: %.1f MB (%.2f GB)\n", label, (double)size / (1ULL << 20), (double)size / (1ULL << 30));
}

static bool check_sd_space(u64 required_size) {

    FsFileSystem *fs = utilsGetSdCardFileSystemObject();
    s64 free_space = 0;
    int r = fsFsGetFreeSpace(fs, "/", &free_space);

    if (R_FAILED(r))
    {
        consolePrint("failed to check SD card space (%x)\n", r);
        return false;
    }

    if (free_space < 0) free_space = 0;

    if ((u64)free_space < required_size)
    {
        consolePrint(BOLDYELLOW "not enough space on SD card\n" RESET);
        print_size("required", required_size);
        print_size("available", (u64)free_space);
        return false;
    }
    return true;
}
typedef enum {
    DUMP_ROMFS,
    DUMP_EXEFS,
    DUMP_BOTH
} DumpMode;

//checks the exefs.nsp checksum
typedef struct
{
    const char *label;  // names EX: "1.0.0 digital"
    const char *hash;   // letters for SHA-256
} KnownHash;

//checks known hashes at the moment
// missing 1.0.1, 1.1.0, 1.2.0
static const KnownHash exefs_hashes[] = {
    { "1.0.0 Physical",  "2a355aace93ebb99df97bdcc2da664d8c27434b5396adc1266b4753fadc378d7" },
    { "1.0.0 Physical",  "8d197e879e29936424b49def2b29cdaf18017d9796f48238f8794626df52b473" },
    { "1.3.0 Physical",  "3b266d58d6829c9cea1699fe79906b77ec98fc1f842e77d7064d5187a9cd432c" },
    { "1.4.0 Digital",   "2a355aace93ebb99df97bdcc2da664d8c27434b5396adc1266b4753fadc378d7" },
};

static const size_t known_exefs_hashes = sizeof(exefs_hashes) / sizeof(exefs_hashes[0]);
static char g_exefsHash[SHA256_HASH_SIZE * 2 + 1] = {0};
static void print_progress_bar(u8 percent) {
    char bar[31];
    u32 filled = (percent * 30) / 100;

    for (u32 i = 0; i < 30; i++) bar[i] = (i < filled) ? '#' : '-';
    bar[30] = '\0';

    consolePrint("\r[%s] %3u%%", bar, percent);
}

// The SHA-256 of the exefs is stored inside the game itself (gamecard or digital copy).
// It reads the exefs section straight out of the Program NCA, the same bytes the downgrader
// dumps, but it never touches the exefs.nsp on the SD card.
#define HASH_BLOCK_SIZE (0x100000)

static bool calculate_sha256(char *output, bool show_progress)
{
    bool success = false, sha_init = false, exefs_init = false;
    TitleUserApplicationData user_app_data = {0};
    NcaContext *nca_ctx = NULL;
    PartitionFileSystemContext exefs_ctx = {0};
    mbedtls_sha256_context sha_ctx;
    u8 hash[SHA256_HASH_SIZE] = {0};
    u8 *buf = NULL;

    if (!output) return false;
    output[0] = '\0';

    if (!titleGetUserApplicationData(0x0100000000010000ull, &user_app_data) || !user_app_data.app_info) goto cleanup;

    u32 program_count = titleGetContentCountByType(user_app_data.app_info, NcmContentType_Program);
    if (!program_count) goto cleanup;

    u8 program_id_offset = get_program_id_offset(user_app_data.app_info, program_count);
    if (program_id_offset >= program_count) goto cleanup;

    nca_ctx = calloc(1, sizeof(NcaContext));
    buf = malloc(HASH_BLOCK_SIZE);
    if (!nca_ctx || !buf) goto cleanup;

    if (!ncaInitializeContext(
      nca_ctx,
      user_app_data.app_info->storage_id,
      (user_app_data.app_info->storage_id == NcmStorageId_GameCard ? HashFileSystemPartitionType_Secure : 0),
      &(user_app_data.app_info->meta_key),
      titleGetContentInfoByTypeAndIdOffset(user_app_data.app_info, NcmContentType_Program, program_id_offset),
      NULL
    )) goto cleanup;

    if (!pfsInitializeContext(&exefs_ctx, &(nca_ctx->fs_ctx[0]))) goto cleanup;
    exefs_init = true;

    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);
    sha_init = true;

    for (u64 offset = 0, blksize = HASH_BLOCK_SIZE; offset < exefs_ctx.size; offset += blksize)
    {
        if ((exefs_ctx.size - offset) < blksize) blksize = (exefs_ctx.size - offset);

        if (!ncaReadFsSection(&(nca_ctx->fs_ctx[0]), buf, blksize, exefs_ctx.offset + offset)) goto cleanup;

        mbedtls_sha256_update(&sha_ctx, buf, blksize);

        if (show_progress) print_progress_bar((u8)(((offset + blksize) * 100) / exefs_ctx.size));
    }

    mbedtls_sha256_finish(&sha_ctx, hash);

    for (u32 i = 0; i < SHA256_HASH_SIZE; i++) sprintf(output + (i * 2), "%02x", hash[i]);
    output[SHA256_HASH_SIZE * 2] = '\0';

    if (show_progress) consolePrint("\n");
    success = true;

cleanup:
    if (sha_init) mbedtls_sha256_free(&sha_ctx);
    if (exefs_init) pfsFreeContext(&exefs_ctx);
    if (buf) free(buf);
    if (nca_ctx) free(nca_ctx);
    titleFreeUserApplicationData(&user_app_data);

    return success;
}

// Returns the label of a matching known hash, or NULL.
static const char *find_known_hash(const char *hash)
{
    for (size_t i = 0; i < known_exefs_hashes; i++) {
        if (!strcmp(hash, exefs_hashes[i].hash)) return exefs_hashes[i].label; }
    return NULL;
}

//refreshes g_exefsHash for the main menu
static void update_exefs_hash(void) {
    g_exefsHash[0] = '\0';
    if (!calculate_sha256(g_exefsHash, false)) g_exefsHash[0] = '\0';
}

static void verify_exefs(void) {

    char hash[SHA256_HASH_SIZE * 2 + 1] = {0};
    //check gamecard use
    TitleUserApplicationData app_data = {0};
    bool is_gamecard = (titleGetUserApplicationData(0x0100000000010000ull, &app_data) && app_data.app_info && app_data.app_info->storage_id == NcmStorageId_GameCard);
    titleFreeUserApplicationData(&app_data);

    consolePrint("Verifying game exefs\n");

    if (calculate_sha256(hash, true)) {

        consolePrint("Your game's exefs\n");
        consolePrint("hash: %s\n", hash);
        const char *label = find_known_hash(hash);
        if (label) {
        consolePrint(BOLDCYAN "Matches: %s\n" RESET, label);

        if(is_gamecard)
        consolePrint(BOLDYELLOW "If odyssey doesn't launch, reinsert your gamecard.\n" RESET);

        }
        else {
        consolePrint(BOLDGREEN "UNIQUE HASH FOUND! \n" RESET);
        consolePrint(BOLDYELLOW "Please report to https://github.com/Skylanderfree/odyssey-downgrade-v3/issues/3 \n" RESET);
        consolePrint(BOLDYELLOW "If you believe this is an error make an issue on GitHub \n" RESET);
        }
    } 
        else {
        consolePrint(BOLDRED "Failed to calculate exefs checksum\n" RESET);
    }
}

bool do_add_downgrade(DumpMode dump_mode) {
    consoleClear();

    bool success = false;
    u32 app_count = 0;
    TitleApplicationMetadata **app_metadata = NULL;
    TitleUserApplicationData user_app_data = {0};

    u8 *buf = NULL;

    NcaContext *base_nca_ctx = NULL;
    RomFileSystemContext romfs_ctx = {0};
    PartitionFileSystemContext exefs_ctx = {0};
    SlimRomFs slim = {0};

    ThreadSharedData shared_data = {0};
    Thread read_thread = {0}, write_thread = {0};

    app_metadata = titleGetApplicationMetadataEntries(false, &app_count);
    if (!app_metadata || !app_count)
    {
        consolePrint("app metadata failed\n");
        goto cleanup;
    }

    consolePrint("app metadata succeeded\n");

    buf = usbAllocatePageAlignedBuffer(BLOCK_SIZE);
    if (!buf)
    {
        consolePrint("buf failed\n");
        goto cleanup;
    }

    consolePrint("buf succeeded\n");

    base_nca_ctx = calloc(1, sizeof(NcaContext));
    if (!base_nca_ctx)
    {
        consolePrint("base nca ctx buf failed\n");
        goto cleanup;
    }

    consolePrint("base nca ctx buf succeeded\n");

    utilsSleep(1);

    int odysseyIdx = -1;
    for(int i = 0; i < app_count; i++) {
        TitleApplicationMetadata* meta = app_metadata[i];

        if(meta->title_id == 0x0100000000010000ull) {
            odysseyIdx = i;
            break;
        }
    }

    if(odysseyIdx == -1) {
        consolePrint(BOLDRED "Failed to find odyssey installed.\n" RESET);
        goto cleanup;
    }

    if(!titleGetUserApplicationData(app_metadata[odysseyIdx]->title_id, &user_app_data) || !user_app_data.app_info) {
        consolePrint(BOLDYELLOW "Looks like odyssey is not detected\n" RESET);
        consolePrint(BOLDYELLOW "make sure that you have it installed or gamecard inserted\n" RESET);
        goto cleanup;
    }

    u32 program_count = titleGetContentCountByType(user_app_data.app_info, NcmContentType_Program);
    if (!program_count)
    {
        consolePrint("base app has no program ncas!\n");
        goto cleanup;
    }

    u8 program_id_offset = get_program_id_offset(user_app_data.app_info, program_count);
    if (program_id_offset >= program_count)
    {
        goto cleanup;
    }

    consolePrint("selected title:\n%s (%016lX)\n\n", app_metadata[odysseyIdx]->name, app_metadata[odysseyIdx]->title_id + program_id_offset);

    if (!ncaInitializeContext(
      base_nca_ctx,
      user_app_data.app_info->storage_id,
      (user_app_data.app_info->storage_id == NcmStorageId_GameCard ? HashFileSystemPartitionType_Secure : 0),
      &(user_app_data.app_info->meta_key),
      titleGetContentInfoByTypeAndIdOffset(user_app_data.app_info, NcmContentType_Program, program_id_offset),
      NULL
    ))
    {
        consolePrint("nca initialize base ctx failed\n");
        goto cleanup;
    }

    if (!romfsInitializeContext(&romfs_ctx, &(base_nca_ctx->fs_ctx[1]), NULL))
    {
        consolePrint("romfs initialize ctx failed\n");
        goto cleanup;
    }
    consolePrint("romfs initialize ctx succeeded\n");

    if (!pfsInitializeContext(&exefs_ctx, &(base_nca_ctx->fs_ctx[0])))
    {
        consolePrint("exefs initialize ctx failed\n");
        goto cleanup;
    }
    consolePrint("exefs initialize ctx succeeded\n");

    bool use_slim = false;
    u64 romfs_size = romfs_ctx.size;

    if (dump_mode != DUMP_EXEFS)
    {
        use_slim = prepare_slim_romfs(&slim, &romfs_ctx, base_nca_ctx, user_app_data.patch_info, program_id_offset);
        if (use_slim)
        {
            romfs_size = slim.total_size;
        } else {
            consolePrint(BOLDRED "can't make a smaller romfs.bin, using the full one\n" RESET);
        }
    }

    u64 required_space = 0;

    if (dump_mode != DUMP_EXEFS)
    required_space += romfs_size;

    if (dump_mode != DUMP_ROMFS)
    required_space += exefs_ctx.size;

    if (dump_mode == DUMP_BOTH)
    required_space += patch_data_size;

    if (!check_sd_space(required_space))
    {
    goto cleanup;
    }
    if (dump_mode == DUMP_EXEFS) {
    shared_data.section_ctx = &(base_nca_ctx->fs_ctx[0]);
    shared_data.total_offset = exefs_ctx.offset;
    shared_data.total_size = exefs_ctx.size;
    shared_data.mode = true;
    }
    else{
    shared_data.section_ctx = &(base_nca_ctx->fs_ctx[1]);
    shared_data.total_offset = romfs_ctx.offset;
    shared_data.total_size = romfs_size;
    shared_data.mode = false;
    shared_data.slim = (use_slim ? &slim : NULL);
    }

    shared_data.data = buf;
    shared_data.data_size = 0;
    shared_data.data_written = 0;

    consolePrint("creating file...");

    const char *output_path = shared_data.mode ? exefs_path : romfs_path;

    if (!utilsCreateConcatenationFile(output_path)) {
        consolePrint("create concatenation file failed\n");
        consolePrint(BOLDYELLOW "If this problem keeps persisting\n" RESET);
        consolePrint(BOLDYELLOW "Use Fix Archive Bit in Hekate and try again\n" RESET);
        goto cleanup;
    }

    consolePrint("done\n");

dump_start:
    consolePrint("creating threads\n");
    utilsCreateThread(&read_thread, read_thread_func, &shared_data, 2);
    utilsCreateThread(&write_thread, write_thread_func, &shared_data, 2);

    u8 prev_time = 0;
    u64 prev_size = 0;
    u8 percent = 0;

    time_t btn_cancel_start_tmr = 0, btn_cancel_end_tmr = 0;
    bool btn_cancel_cur_state = false, btn_cancel_prev_state = false;

    utilsSetLongRunningProcessState(true);

    consolePrint(BOLDYELLOW "hold b to cancel\n\n" RESET);

    time_t start = time(NULL);

    while(shared_data.data_written < shared_data.total_size)
    {
        if (shared_data.read_error || shared_data.write_error) break;

        struct tm ts = {0};
        time_t now = time(NULL);
        localtime_r(&now, &ts);

        size_t size = shared_data.data_written;

        utilsScanPads();
        btn_cancel_cur_state = (utilsGetButtonsHeld() & HidNpadButton_B);

        if (btn_cancel_cur_state && btn_cancel_cur_state != btn_cancel_prev_state)
        {
            btn_cancel_start_tmr = now;
        } else
        if (btn_cancel_cur_state && btn_cancel_cur_state == btn_cancel_prev_state)
        {
            btn_cancel_end_tmr = now;
            if ((btn_cancel_end_tmr - btn_cancel_start_tmr) >= 3)
            {
                mutexLock(&g_fileMutex);
                shared_data.transfer_cancelled = true;
                mutexUnlock(&g_fileMutex);
                //Wake these up so it doesn't freeze when holding B
                condvarWakeAll(&g_readCondvar);
                condvarWakeAll(&g_writeCondvar);
                break;
            }
        } else {
            btn_cancel_start_tmr = btn_cancel_end_tmr = 0;
        }

        btn_cancel_prev_state = btn_cancel_cur_state;

        if (prev_time == ts.tm_sec || prev_size == size) continue;

        percent = (u8)((size * 100) / shared_data.total_size);

        prev_time = ts.tm_sec;
        prev_size = size;

        printf("%lu / %lu (%u%%) | Time elapsed: %lu\n", size, shared_data.total_size, percent, (now - start));
        consoleUpdate(NULL);
    }

    start = (time(NULL) - start);

    consolePrint("\nwaiting for threads to join\n");
    utilsJoinThread(&read_thread);
    consolePrint("read_thread done: %lu\n", time(NULL));
    utilsJoinThread(&write_thread);
    consolePrint("write_thread done: %lu\n", time(NULL));

    utilsSetLongRunningProcessState(false);

    if (shared_data.read_error || shared_data.write_error)
    {
        consolePrint("i/o error\n");
        goto cleanup;
    }

    fclose(shared_data.fd);

    if (shared_data.transfer_cancelled)
    {
        consolePrint("process cancelled\n");
        goto cleanup;
    }

    consolePrint("process completed in %lu seconds\n", start);

    if (dump_mode == DUMP_BOTH && shared_data.mode == false) {
        shared_data.section_ctx = &(base_nca_ctx->fs_ctx[0]);
        shared_data.total_offset = exefs_ctx.offset;
        shared_data.total_size = exefs_ctx.size;
        shared_data.mode = true;
        shared_data.slim = NULL;

        shared_data.data = buf;
        shared_data.data_size = 0;
        shared_data.data_written = 0;
        goto dump_start;
    }
    success = true;
cleanup:
    slim_romfs_free(&slim);
    romfsFreeContext(&romfs_ctx);
    pfsFreeContext(&exefs_ctx);
    if (base_nca_ctx) free(base_nca_ctx);

    titleFreeUserApplicationData(&user_app_data);

    if (buf) free(buf);

    if (app_metadata) free(app_metadata);

    return success;
}

void do_add_patch() {
    consoleClear();
    int r = write_patch();
    if (R_FAILED(r)) consolePrint("failed to write patch (%x)\n", r);
}
    // Combine downgrade & patch into one action
void do_add_downgrade_patch() {
    consoleClear();
    // If downgrade is cancelled then patch is not applied
    if (!do_add_downgrade(DUMP_BOTH))
    {
        consolePrint(BOLDRED "downgrade and patch have been cancelled\n" RESET);
        consolePrint("press any button to exit\n");
        utilsWaitForButtonPress(0);
        return;
    }
    do_add_patch();

    consoleClear();
    consolePrint(BOLDGREEN "downgrade and patch have been added\n" RESET);
    verify_exefs();
    consolePrint("press any button to exit\n");
    utilsWaitForButtonPress(0);
}

void do_remove_downgrade() {
    consoleClear();

    int r = remove_sd_file_any(romfs_path);
    if(R_FAILED(r)) {
        consolePrint("failed to delete romfs.bin (%x)\n", r);
        return;
    }

    r = remove_sd_file_any(exefs_path);
    if(R_FAILED(r)) {
        consolePrint("failed to delete exefs.nsp (%x)\n", r);
        return;
    }
}

void do_remove_patch() {
    consoleClear();
    FsFileSystem* fs = utilsGetSdCardFileSystemObject();

    int r = fsFsDeleteFile(fs, patch_path + sdmc_prefix_length);
    if(R_FAILED(r) && r != R_PATH_DOESNT_EXIST) {
        consolePrint("failed to delete patch (%x)\n", r);
        return;
    }

    utilsCommitSdCardFileSystemChanges();
}
    // Combine both actions to remove downgrade & patch
void do_remove_downgrade_patch() {
    consoleClear();

    do_remove_downgrade();
    do_remove_patch();

    consoleClear();
    consolePrint("downgrade and patch removed\n");
    consolePrint("press any button to exit\n");
    utilsWaitForButtonPress(0);
}

//removes all downgrade files whether stored or appiled
void do_remove_all_files() {
    consoleClear();
    bool ok = true;

    do_remove_downgrade();
    do_remove_patch();

    if (ok) consolePrint("downgrade removed\n");
    consolePrint("press any button to exit\n");
    utilsWaitForButtonPress(0);
}

typedef enum _status_t {
    STATUS_NONE         = 0,
    STATUS_DOWNGRADE    = 1 << 0,
    STATUS_PATCH        = 1 << 1,
} status_t;


static status_t get_status() {
    status_t status = STATUS_NONE;

    // checks if both downgrade & patch are applied
    if(utilsCheckIfFileExists(romfs_path) && 
    utilsCheckIfFileExists(exefs_path) &&
    utilsCheckIfFileExists(patch_path))
    {
        status |= STATUS_DOWNGRADE;
        write_patch();
    }

    // refresh the exefs.nsp hash
    update_exefs_hash();

    return status;
}

    #define MENU_COUNT (2)

    static const char *const menu_names[MENU_COUNT] = {
    "Apply downgrade",
    "Remove downgrade",
    };

static void (*const menu_funcs[MENU_COUNT])(void) = {
    do_add_downgrade_patch,
    do_remove_downgrade_patch,
    };

int main(int argc, char *argv[])
{
    int ret = 0;

    if (!utilsInitializeResources())
    {
        ret = -1;
        goto out;
    }

    /* Configure input. */
    /* Up to 8 different, full controller inputs. */
    /* Individual Joy-Cons not supported. */
    padConfigureInput(8, HidNpadStyleSet_NpadFullCtrl);
    padInitializeWithMask(&g_padState, 0x1000000FFUL);

    consoleInit(NULL);

    utilsCreateDirectoryTree(romfs_path, false);
    utilsCreateDirectoryTree(exefs_path, false);
    utilsCreateDirectoryTree(patch_path, false);

    bool applet_status;
    int selected_idx = 0;

    status_t status = get_status();

    while((applet_status = appletMainLoop()))
    {
        consoleClear();
        printf("odyssey downgrade\npress + to exit.\n\n");

        for(u32 i = 0; i < MENU_COUNT; i++)
        {
            printf("%s%s\n", i == selected_idx ? " -> " : "    ", menu_names[i]);
        }
        printf("\n");

        if(status & STATUS_DOWNGRADE) {
            printf(BOLDGREEN "Downgrade is already added.\n" RESET);
        } else {
            printf(BOLDRED "Downgrade is not added.\n" RESET);
        }
        if (g_exefsHash[0])
        {
            const char *label = find_known_hash(g_exefsHash);
            printf("Your hash: \n%s\n", g_exefsHash);
            if (label) printf(BOLDCYAN "Matches: %s\n" RESET, label);
            else printf(BOLDYELLOW "Unique hash\n" RESET);
        }

        fflush(stdout);
        consoleUpdate(NULL);

        u64 btn_down = 0, btn_held = 0;
        while((applet_status = appletMainLoop()))
        {
            utilsScanPads();
            btn_down = utilsGetButtonsDown();
            btn_held = utilsGetButtonsHeld();
            if (btn_down || btn_held) break;
        }

        if (btn_down & HidNpadButton_A)
        {
            menu_funcs[selected_idx]();
            status = get_status();
            continue;

        } else
        if ((btn_down & HidNpadButton_Down) || (btn_held & (HidNpadButton_StickLDown | HidNpadButton_StickRDown)))
        {
            selected_idx++;

            if (selected_idx >= MENU_COUNT)
            {
                if (btn_down & HidNpadButton_Down)
                {
                    selected_idx = 0;
                } else {
                    selected_idx = (MENU_COUNT - 1);
                }
            }
        } else
        if ((btn_down & HidNpadButton_Up) || (btn_held & (HidNpadButton_StickLUp | HidNpadButton_StickRUp)))
        {
            selected_idx--;

            if (selected_idx < 0)
            {
                if (btn_down & HidNpadButton_Up)
                {
                    selected_idx = (MENU_COUNT - 1);
                } else {
                    selected_idx = 0;
                }
            }
        } else
        if ((btn_down & HidNpadButton_Plus) || (btn_down & HiddbgNpadButton_Home))
        {
            break;
        }

        if (btn_held & (HidNpadButton_StickLDown | HidNpadButton_StickRDown | HidNpadButton_StickLUp | HidNpadButton_StickRUp)) svcSleepThread(50000000); // 50 ms
    }

out:
    utilsCloseResources();

    consoleExit(NULL);

    return ret;
}