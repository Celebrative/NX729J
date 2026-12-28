// SPDX-License-Identifier: BSD-2-Clause-Patent
// Firmware files for the remote processors (they are never part of the build), from one of two places:
// - "modem:NAME": the device's own split image NAME.b00, NAME.b01, ... in /image of its firmware partition (modem_a, else modem_b), a
//   FAT volume read in place through the UFS driver (read only; nothing is installed and the boot image does not grow);
// - any other path: a file on a mounted volume (such as adsp.mbn installed by the owner below /private/var/firmware), read through VFS.
// Plain reads on the caller's thread: the ADSP thread is the only caller and it runs no interrupt work, so a slow read only delays that
// bring-up.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <IOKit/IOLib.h>
#include "FatVolume.h"
#include "QcomMdt.h"

int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);

extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));

// ---- the firmware partition ----
struct partition {
    uint32_t lun;
    uint64_t first;
    uint64_t cached;  // block in block (UINT64_MAX: none)
    uint8_t block[4096];
};
static struct partition *gPart;
static FatVolume *gVolume;

// Bytes of the partition: whole blocks straight into to, the ends of a range through the one-block cache.
static int partitionRead(void *context, uint64_t offset, void *to, size_t length)
{
    struct partition *p = context;
    uint8_t *out = to;
    while (length) {
        const uint64_t lba = offset / 4096;
        const size_t within = (size_t)(offset % 4096);
        if (!within && length >= 4096) {
            const uint32_t n = length / 4096 > 256 ? 256 : (uint32_t)(length / 4096);
            if (!native_ufs_part_read(p->lun, p->first + lba, n, out)) return EIO;
            out += (size_t)n * 4096; offset += (uint64_t)n * 4096; length -= (size_t)n * 4096;
            continue;
        }
        if (p->cached != lba) {
            p->cached = UINT64_MAX;
            if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return EIO;
            p->cached = lba;
        }
        const size_t take = 4096 - within < length ? 4096 - within : length;
        memcpy(out, p->block + within, take);
        out += take; offset += take; length -= take;
    }
    return 0;
}

// ---- firmware partition lock and modem file reads (TFTP) ----
static IOLock *gFatLock;

static IOLock *fatLock(void)
{
    if (!gFatLock) gFatLock = IOLockAlloc();
    return gFatLock;
}

static int mountPartition(void)
{
    static const char *const names[] = {"modem_a", "modem_b"};
    if (gVolume) return 0;
    if (!native_ufs_part_find || !native_ufs_part_read) return ENXIO;
    struct partition *p = IOMallocType(struct partition);
    FatVolume *v = IOMallocType(FatVolume);
    int rc = ENOENT;
    for (unsigned i = 0; i < 2 && rc; ++i) {
        uint64_t blocks = 0;
        // ENXIO while the UFS driver is not ready yet: the caller tries again later
        if (!native_ufs_part_find(names[i], &p->lun, &p->first, &blocks)) {rc = ENXIO; continue;}
        p->cached = UINT64_MAX;
        rc = fat_mount(v, blocks * 4096, partitionRead, p) ? EFTYPE : 0;
    }
    if (rc) {IOFreeType(p, struct partition); IOFreeType(v, FatVolume); return rc;}
    gPart = p;
    gVolume = v;
    return 0;
}

struct modem_image {
    QcomMdtSplit split;
    FatFile piece[QCOM_MDT_MAX_SEGMENTS];
};

static int pieceRead(void *context, unsigned piece, uint64_t offset, void *to, size_t length)
{
    struct modem_image *m = context;
    return fat_read(gVolume, &m->piece[piece], offset, to, length);
}

static int openModemLocked(const char *name, struct modem_image **image, uint64_t *size)
{
    char path[48];
    int rc = mountPartition();
    if (rc) return rc;
    struct modem_image *m = IOMallocType(struct modem_image);
    snprintf(path, sizeof path, "image/%s.b00", name);
    FatFile headers;
    rc = fat_open(gVolume, path, &headers);
    if (rc == FatNotFound) rc = ENOENT;
    else if (rc) rc = EIO;
    else if (headers.size < 52 || headers.size > 64 * 1024) rc = EFTYPE;
    uint8_t *bytes = rc ? NULL : IOMallocData(headers.size);
    if (!rc && fat_read(gVolume, &headers, 0, bytes, headers.size)) rc = EIO;
    if (!rc && qcom_mdt_split(&m->split, bytes, headers.size)) rc = EFTYPE;
    if (bytes) IOFreeData(bytes, headers.size);
    for (unsigned i = 0; !rc && i < m->split.count; ++i) {
        if (!m->split.piece[i].size) continue;
        snprintf(path, sizeof path, "image/%s.b%02u", name, i);
        if (fat_open(gVolume, path, &m->piece[i])) rc = ENOENT;
        else if (m->piece[i].size < m->split.piece[i].size) rc = EFTYPE;
    }
    if (rc) {IOFreeType(m, struct modem_image); return rc;}
    *image = m;
    *size = m->split.size;
    return 0;
}

static int openModem(const char *name, struct modem_image **image, uint64_t *size)
{
    IOLock *lock = fatLock();
    if (!lock) return ENOMEM;
    IOLockLock(lock);
    const int rc = openModemLocked(name, image, size);
    IOLockUnlock(lock);
    return rc;
}

// ---- both kinds ----
struct sheng_fw {
    vnode_t vnode;
    struct modem_image *modem;
};

int sheng_fw_open(const char *path, void **handle, uint64_t *size)
{
    struct sheng_fw *fw = IOMallocType(struct sheng_fw);
    int error;
    if (!strncmp(path, "modem:", 6)) {
        error = openModem(path + 6, &fw->modem, size);
    } else {
        vfs_context_t ctx = vfs_context_kernel();
        struct vnode_attr va;
        error = vnode_open(path, FREAD, 0, 0, &fw->vnode, ctx);
        if (!error) {
            VATTR_INIT(&va);
            VATTR_WANTED(&va, va_data_size);
            if ((error = vnode_getattr(fw->vnode, &va, ctx)) || !VATTR_IS_SUPPORTED(&va, va_data_size) || !va.va_data_size) {
                vnode_close(fw->vnode, FREAD, ctx);
                fw->vnode = NULLVP;
                if (!error) error = EFTYPE;
            } else {
                *size = va.va_data_size;
            }
        }
    }
    if (error) {IOFreeType(fw, struct sheng_fw); return error;}
    *handle = fw;
    return 0;
}

int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length)
{
    struct sheng_fw *fw = handle;
    if (fw->modem) {
        IOLock *lock = fatLock();
        if (!lock) return ENOMEM;
        IOLockLock(lock);
        const int rc = qcom_mdt_split_read(&fw->modem->split, pieceRead, fw->modem, offset, to, length);
        IOLockUnlock(lock);
        return rc ? EIO : 0;
    }
    vfs_context_t ctx = vfs_context_kernel();
    uint8_t *out = (uint8_t *)to;
    while (length) {
        const int want = length > (1u << 30) ? (1 << 30) : (int)length;
        int resid = want;
        const int error = vn_rdwr(UIO_READ, fw->vnode, (caddr_t)out, want, (off_t)offset, UIO_SYSSPACE, IO_NOAUTH,
                                  vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        if (error) return error;
        if (resid == want) return EIO;  /* end of file before the bytes asked for */
        out += want - resid;
        offset += (uint64_t)(want - resid);
        length -= (size_t)(want - resid);
    }
    return 0;
}

void sheng_fw_close(void *handle)
{
    struct sheng_fw *fw = handle;
    if (!fw) return;
    if (fw->modem) IOFreeType(fw->modem, struct modem_image);
    if (fw->vnode) vnode_close(fw->vnode, FREAD, vfs_context_kernel());
    IOFreeType(fw, struct sheng_fw);
}

/* ---- read-only modem file access for TFTP carrier configuration (/image/<path> on the firmware volume) ----
 * The returned pointer has a 16-byte header in front carrying its size for sheng_fw_free_file. */
struct modem_file_header {
    uint64_t size;
    uint64_t magic;
};
#define MODEM_FILE_MAGIC 0x4e5846494c450001ull
#define MODEM_FILE_MAX (8u << 20)

int sheng_fw_read_file(const char *name, uint8_t **out, uint32_t *length)
{
    if (!name || !name[0] || !out || !length) return EINVAL;
    const char *path = name;
    while (*path == '/') ++path;
    if (!strncmp(path, "readonly/firmware/", 18)) path += 18;
    if (!strncmp(path, "image/", 6)) path += 6;
    if (!*path) return EINVAL;
    for (const char *p = path; *p; ++p) {
        if (p[0] == '.' && p[1] == '.') return EINVAL;
        if ((uint8_t)*p < 0x20u) return EINVAL;
    }
    IOLock *lock = fatLock();
    if (!lock) return ENOMEM;
    IOLockLock(lock);
    int rc = mountPartition();
    FatFile file = {0, 0, 0};
    if (!rc) {
        /* Requests normally name image-relative paths. Different vendor firmware revisions strip or add the
         * modem_pr/mcfg/configs prefix, so try the exact path first and the two vendor layouts after it. */
        char candidates[10][192];
        unsigned count = 0;
        snprintf(candidates[count++], sizeof candidates[0], "image/%s", path);
        if (!strncmp(path, "modem_pr/", 9))
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/mcfg/configs/%s", path + 9);
        if (!strncmp(path, "modem_pr/mcfg/configs/", 22))
            snprintf(candidates[count++], sizeof candidates[0], "image/%s", path);
        if (!strncmp(path, "mcfg_sw/", 8))
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/mcfg/configs/%s", path);
        if (!strncmp(path, "mcfg/", 5))
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/%s", path);
        if (!strchr(path, '/')) {
            /* The modem may ask for bare mcfg_sw.mbn / so file names; try the vendor image layouts. */
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/%s", path);
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/mcfg/configs/%s", path);
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/mcfg/configs/mcfg_sw/%s", path);
            snprintf(candidates[count++], sizeof candidates[0], "image/modem_pr/so/%s", path);
        }
        rc = FatNotFound;
        for (unsigned i = 0; i < count; ++i) {
            const int open_rc = fat_open(gVolume, candidates[i], &file);
            if (open_rc == FatOk && !file.directory) {rc = FatOk; break;}
            rc = open_rc;
        }
        if (rc == FatOk && file.directory) rc = FatIsDirectory;
        if (rc == FatIsDirectory) rc = EISDIR;
        else if (rc == FatNotFound) rc = ENOENT;
        else if (rc != FatOk) rc = EIO;
        else if (!file.size || file.size > MODEM_FILE_MAX || file.size > UINT32_MAX) rc = EFBIG;
    }
    uint8_t *raw = NULL;
    if (!rc) {
        const uint64_t alloc_bytes = sizeof(struct modem_file_header) + (uint64_t)file.size;
        raw = (uint8_t *)IOMallocData((size_t)alloc_bytes);
        if (!raw) rc = ENOMEM;
    }
    if (!rc) {
        struct modem_file_header *h = (struct modem_file_header *)raw;
        h->size = file.size;
        h->magic = MODEM_FILE_MAGIC;
        uint8_t *data = raw + sizeof *h;
        if (fat_read(gVolume, &file, 0, data, (size_t)file.size)) rc = EIO;
        else {
            *out = data;
            *length = (uint32_t)file.size;
        }
    }
    IOLockUnlock(lock);
    if (rc) {
        if (raw) IOFreeData(raw, sizeof(struct modem_file_header) + (size_t)file.size);
        return rc;
    }
    return 0;
}

void sheng_fw_free_file(uint8_t *data)
{
    if (!data) return;
    struct modem_file_header *h = (struct modem_file_header *)data - 1;
    if (h->magic != MODEM_FILE_MAGIC) return;
    IOFreeData(h, sizeof(struct modem_file_header) + (size_t)h->size);
}

/* Range/stat reader for one split firmware piece (for example "modem.b00" or "ipa_fws.b01") on the
 * in-place firmware partition FAT: image/<name>.  The upstream PAS loader reads the .mdt header from
 * piece .b00 and then each .bNN segment in 256 KiB ranges, so this streams the FAT directly instead
 * of allocating multi-megabyte blobs.  A null destination with zero length queries the file size. */
int sheng_fw_read_image(const char *name, uint64_t offset, void *to, size_t length, uint64_t *size_out)
{
    if (!name || !name[0] || (length && !to)) return EINVAL;
    size_t n = 0;
    for (const char *p = name; *p; ++p, ++n) {
        if (n >= 96u || *p == '/' || *p == '\\' || (uint8_t)*p < 0x20u) return EINVAL;
        if (p[0] == '.' && p[1] == '.') return EINVAL;
    }
    char path[128];
    const int pn = snprintf(path, sizeof path, "image/%s", name);
    if (pn <= 0 || (size_t)pn >= sizeof path) return ENAMETOOLONG;
    IOLock *lock = fatLock();
    if (!lock) return ENOMEM;
    IOLockLock(lock);
    int rc = mountPartition();
    FatFile file = {0, 0, 0};
    if (!rc) {
        rc = fat_open(gVolume, path, &file);
        if (rc == FatNotFound) rc = ENOENT;
        else if (rc == FatIsDirectory || file.directory) rc = EISDIR;
        else if (rc != FatOk) rc = EIO;
    }
    if (!rc && size_out) *size_out = file.size;
    if (!rc && length) {
        if (offset > file.size || length > (uint64_t)file.size - offset) rc = ERANGE;
        else if (fat_read(gVolume, &file, offset, to, length) != FatOk) rc = EIO;
    }
    IOLockUnlock(lock);
    return rc;
}
