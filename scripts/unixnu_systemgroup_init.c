// SPDX-License-Identifier: MIT
// Owner bring-up helper for NX729J iOS 27.0.1 (24A446).
//
// The preserved iOS Data store was created by an owner seed that bypasses the
// first-boot data migration.  containermanagerd creates app data containers on
// demand, but system group (class 13) and application group (class 7) containers
// are normally produced by that migration.  Without them sandboxd logs
// "no system group container path found for group ..." whenever a daemon using
// one starts (iconservicesagent / ReportCrashService / atc / ...), and
// iconservicesagent cannot resolve its icon cache at
// systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache.
//
// This helper runs once as root from an owner launchd job at boot.  It creates
// only missing containers, never overwrites existing metadata or files, and
// writes the binary MobileContainerManager metadata plist that containermanagerd
// expects.  Directory modes leave the container writable by its intended
// non-root daemons/users (system group caches 0777; app groups owned by mobile).
//
// Build for device:
//   xcrun --sdk iphoneos clang -target arm64e-apple-ios27.0 -isysroot SDK \
//       -O2 -Wall -Wextra -Werror -framework CoreFoundation \
//       unixnu_systemgroup_init.c -o unixnu-systemgroup-init
// Host test: -DUNIXNU_HOST_TEST with UNIXNU_SYSTEMGROUP_ROOT=<tempdir>.

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef UNIXNU_HOST_TEST
// Private libsystem_containermanager SPIs (present in the iOS 27 libSystem.B
// export set; declarations are not in the public SDK).  They ask
// containermanagerd itself to create and register missing group containers,
// which is required because containermanagerd caches class 7/13 directory
// scans in memory.  The trailing error out parameter is a uint64_t status
// (1 on success, otherwise an MCM error code), not an int.
extern char *container_create_or_lookup_app_group_path_by_app_group_identifier(const char *identifier,
                                                                                uint64_t *error);
extern void *container_create_or_lookup_system_group_paths(const char *identifier, uint64_t *error);
extern char *container_system_group_path_for_identifier(const char *identifier,
                                                        const char *group_identifier,
                                                        uint64_t *error);
#endif

#define MAX_PATH_LEN 768
#define MOBILE_UID 501
#define MOBILE_GID 501

static const char *g_root = "";
#ifdef UNIXNU_HOST_TEST
static char g_host_root[MAX_PATH_LEN];
#endif

static const char *const kSystemGroups[] = {
    "systemgroup.com.apple.AssetCacheServices.diskCache",
    "systemgroup.com.apple.DeviceActivity",
    "systemgroup.com.apple.Diagnostics",
    "systemgroup.com.apple.DiagnosticsKit",
    "systemgroup.com.apple.ReportMemoryException",
    "systemgroup.com.apple.VideoSubscriberAccount",
    "systemgroup.com.apple.WiFiAssist",
    "systemgroup.com.apple.accessorysetupkit",
    "systemgroup.com.apple.appstored",
    "systemgroup.com.apple.bluetooth",
    "systemgroup.com.apple.codecoveragedata",
    "systemgroup.com.apple.configurationprofiles",
    "systemgroup.com.apple.coreanalytics",
    "systemgroup.com.apple.dt.previews",
    "systemgroup.com.apple.geod",
    "systemgroup.com.apple.icloud.findmydevice.managed",
    "systemgroup.com.apple.icloud.fmipcore.MockingContainer",
    "systemgroup.com.apple.icloud.ifccd",
    "systemgroup.com.apple.icloud.searchpartyd.sharedsettings",
    "systemgroup.com.apple.icloudMCCKit",
    "systemgroup.com.apple.installcoordinationd",
    "systemgroup.com.apple.lsd",
    "systemgroup.com.apple.lsd.iconscache",
    "systemgroup.com.apple.lskdrl",
    "systemgroup.com.apple.managedsettings",
    "systemgroup.com.apple.media.books.managed",
    "systemgroup.com.apple.media.shared.books",
    "systemgroup.com.apple.mobile.installationhelperlogs",
    "systemgroup.com.apple.mobileactivationd",
    "systemgroup.com.apple.mobilegestaltcache",
    "systemgroup.com.apple.mobilestorageproxy",
    "systemgroup.com.apple.mobiletimerd",
    "systemgroup.com.apple.nearbyd.datastore",
    "systemgroup.com.apple.nsurlstoragedresources",
    "systemgroup.com.apple.ondemandresources",
    "systemgroup.com.apple.osanalytics",
    "systemgroup.com.apple.pisco.suinfo",
    "systemgroup.com.apple.powerexceptions",
    "systemgroup.com.apple.powerlog",
    "systemgroup.com.apple.regulatory_images",
    "systemgroup.com.apple.safetyalerts",
    "systemgroup.com.apple.sharedpclogging",
    "systemgroup.com.apple.userimagecache",
};

static const char *const kAppGroups[] = {
    "243LU875E5.groups.com.apple.podcasts",
    "com.apple.CoreODI",
    "com.apple.Home.group",
    "com.apple.MailPersonaStorage",
    "com.apple.MusicUI.engagement",
    "com.apple.PreviewLegacySignaturesConversion",
    "com.apple.SonicKit",
    "group.com.apple.AdaptiveMusicApp",
    "group.com.apple.BrowserKit",
    "group.com.apple.CloudDocs",
    "group.com.apple.CoreSpeech",
    "group.com.apple.DocumentManager",
    "group.com.apple.FaceTime",
    "group.com.apple.FileProvider.LocalStorage",
    "group.com.apple.Fitness",
    "group.com.apple.GenerativePlayground",
    "group.com.apple.Health",
    "group.com.apple.Journal",
    "group.com.apple.ManagedSettings",
    "group.com.apple.Maps",
    "group.com.apple.Music",
    "group.com.apple.PegasusConfiguration",
    "group.com.apple.ScreenContinuityServices",
    "group.com.apple.ScreenTime",
    "group.com.apple.SuggestedImage.SharedSecureContainer",
    "group.com.apple.TVRemote",
    "group.com.apple.VisualIntelligenceCamera",
    "group.com.apple.VoiceMemos.shared",
    "group.com.apple.accessibility.voicebanking",
    "group.com.apple.assistant.shared",
    "group.com.apple.bridge",
    "group.com.apple.calendar",
    "group.com.apple.callintelligence",
    "group.com.apple.camera",
    "group.com.apple.camera.lockscreen",
    "group.com.apple.chronod",
    "group.com.apple.contacts.private-access",
    "group.com.apple.creatorstudio",
    "group.com.apple.dockKit.SecureTracking",
    "group.com.apple.feedback",
    "group.com.apple.freeform",
    "group.com.apple.hashtagImages",
    "group.com.apple.iBooks",
    "group.com.apple.icloud.findmydevice.magsafe",
    "group.com.apple.icloud.findmydevice.shared-configuration",
    "group.com.apple.icloud.fm",
    "group.com.apple.intelligenceflow",
    "group.com.apple.ip.redirects",
    "group.com.apple.mail",
    "group.com.apple.mobileslideshow.PhotosFileProvider",
    "group.com.apple.moments",
    "group.com.apple.musicd",
    "group.com.apple.musicrecognition",
    "group.com.apple.news",
    "group.com.apple.newsd",
    "group.com.apple.notes",
    "group.com.apple.notes.import",
    "group.com.apple.people",
    "group.com.apple.printcenter",
    "group.com.apple.private.translation",
    "group.com.apple.reminders",
    "group.com.apple.safari",
    "group.com.apple.servicesintelligenced",
    "group.com.apple.sharingd",
    "group.com.apple.shortcuts",
    "group.com.apple.sports",
    "group.com.apple.stocks",
    "group.com.apple.stocks-news",
    "group.com.apple.storekit",
    "group.com.apple.tips",
    "group.com.apple.tipsnext",
    "group.com.apple.tv.sharedcontainer",
    "group.com.apple.weather",
    "group.com.apple.weather.internal",
    "group.homedevicesetup.diagnostics",
    "group.is.workflow.my.app",
    "group.is.workflow.shortcuts",
    "group.tvappservices.container",
};

static int g_errors;
static int g_created;
static int g_skipped;

static int path_join(char *out, size_t cap, const char *rel)
{
    int n = snprintf(out, cap, "%s%s", g_root, rel);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int mkdir_one(const char *path, mode_t mode, uid_t uid, gid_t gid, int *made)
{
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (!S_ISDIR(st.st_mode))
            return ENOTDIR;
        if (made)
            *made = 0;
        return 0;
    }
    if (mkdir(path, mode) != 0) {
        if (errno == EEXIST)
            return 0;
        return errno;
    }
#ifndef UNIXNU_HOST_TEST
    if (chown(path, uid, gid) != 0)
        return errno;
#else
    (void)uid;
    (void)gid;
#endif
    if (chmod(path, mode) != 0)
        return errno;
    if (made)
        *made = 1;
    return 0;
}

// mkdir -p relative to g_root; creates each missing component with mode and
// owner.  Existing components are never re-owned or re-moded.
static int mkdir_p(const char *rel, mode_t mode, uid_t uid, gid_t gid, int *created_any)
{
    char full[MAX_PATH_LEN];
    if (path_join(full, sizeof full, rel) != 0)
        return ENAMETOOLONG;
    size_t root_len = strlen(g_root);
    for (size_t i = root_len + 1; full[i]; ++i) {
        if (full[i] != '/')
            continue;
        full[i] = 0;
        int made = 0;
        int err = mkdir_one(full, mode, uid, gid, &made);
        if (err)
            return err;
        if (made && created_any)
            *created_any = 1;
        full[i] = '/';
    }
    int made = 0;
    int err = mkdir_one(full, mode, uid, gid, &made);
    if (!err && made && created_any)
        *created_any = 1;
    return err;
}

static int write_data_atomic(const char *path, const void *bytes, size_t len, mode_t mode)
{
    char tmp[MAX_PATH_LEN];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid()) >= (int)sizeof tmp)
        return ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, mode);
    if (fd < 0)
        return errno;
    const unsigned char *p = bytes;
    size_t done = 0;
    int err = 0;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            err = errno;
            break;
        }
        done += (size_t)n;
    }
    if (!err && fsync(fd) != 0)
        err = errno;
    if (close(fd) != 0 && !err)
        err = errno;
    if (err) {
        unlink(tmp);
        return err;
    }
    if (chmod(tmp, mode) != 0)
        err = errno;
    if (!err && rename(tmp, path) != 0)
        err = errno;
    if (err)
        unlink(tmp);
    return err;
}

static void dict_set_int(CFMutableDictionaryRef dict, CFStringRef key, int value)
{
    CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &value);
    if (number) {
        CFDictionarySetValue(dict, key, number);
        CFRelease(number);
    }
}

static int write_metadata(const char *metadata_path, const char *identifier, int app_group)
{
    int err = 0;
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef info = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    CFStringRef cf_ident = CFStringCreateWithCString(kCFAllocatorDefault, identifier, kCFStringEncodingUTF8);
    CFUUIDRef uuid = CFUUIDCreate(kCFAllocatorDefault);
    CFStringRef cf_uuid = CFUUIDCreateString(kCFAllocatorDefault, uuid);
    CFMutableDictionaryRef identity = NULL;
    if (!dict || !info || !cf_ident || !uuid || !cf_uuid) {
        err = ENOMEM;
        goto done;
    }
    CFDictionarySetValue(dict, CFSTR("MCMMetadataIdentifier"), cf_ident);
    CFDictionarySetValue(dict, CFSTR("MCMMetadataUUID"), cf_uuid);
    dict_set_int(dict, CFSTR("MCMMetadataSchemaVersion"), 1);
    if (app_group) {
        identity = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
        if (!identity) {
            err = ENOMEM;
            goto done;
        }
        dict_set_int(dict, CFSTR("MCMMetadataActiveDPClass"), -1);
        dict_set_int(dict, CFSTR("MCMMetadataContentClass"), 7);
        dict_set_int(dict, CFSTR("MCMMetadataVersion"), 6);
        dict_set_int(info, CFSTR("com.apple.MobileInstallation.ContentProtectionClass"), -1);
        dict_set_int(identity, CFSTR("posixUID"), MOBILE_UID);
        dict_set_int(identity, CFSTR("posixGID"), MOBILE_GID);
        dict_set_int(identity, CFSTR("type"), 2);
        CFDictionarySetValue(identity, CFSTR("version"), CFSTR("2"));
        CFDictionarySetValue(dict, CFSTR("MCMMetadataUserIdentity"), identity);
    } else {
        // Class 13 system group containers use the global system identity and
        // omit MCMMetadataUserIdentity, like class 12 system containers.
        dict_set_int(dict, CFSTR("MCMMetadataActiveDPClass"), 0);
        dict_set_int(dict, CFSTR("MCMMetadataContentClass"), 13);
        dict_set_int(dict, CFSTR("MCMMetadataVersion"), 7);
        dict_set_int(info, CFSTR("com.apple.MobileInstallation.ContentProtectionClass"), 0);
    }
    CFDictionarySetValue(dict, CFSTR("MCMMetadataInfo"), info);

    CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, dict, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (!data) {
        err = ENOMEM;
        goto done;
    }
    err = write_data_atomic(metadata_path, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data), 0644);
    CFRelease(data);
done:
    if (identity) CFRelease(identity);
    if (cf_uuid) CFRelease(cf_uuid);
    if (uuid) CFRelease(uuid);
    if (cf_ident) CFRelease(cf_ident);
    if (info) CFRelease(info);
    if (dict) CFRelease(dict);
    return err;
}

static int metadata_exists(const char *metadata_path)
{
    struct stat st;
    return lstat(metadata_path, &st) == 0 && S_ISREG(st.st_mode);
}

static int ensure_subdir(const char *container_rel, const char *sub, uid_t uid, gid_t gid)
{
    char rel[MAX_PATH_LEN];
    if (snprintf(rel, sizeof rel, "%s/%s", container_rel, sub) >= (int)sizeof rel)
        return ENAMETOOLONG;
    return mkdir_p(rel, 0777, uid, gid, NULL);
}

static void ensure_system_group(const char *identifier)
{
    char rel[MAX_PATH_LEN], meta_rel[MAX_PATH_LEN], meta_path[MAX_PATH_LEN];
    if (snprintf(rel, sizeof rel, "/private/var/containers/Shared/SystemGroup/%s", identifier) >= (int)sizeof rel ||
        snprintf(meta_rel, sizeof meta_rel, "%s/.com.apple.mobile_container_manager.metadata.plist", rel) >= (int)sizeof meta_rel ||
        path_join(meta_path, sizeof meta_path, meta_rel) != 0) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: path too long for %s\n", identifier);
        return;
    }
    if (metadata_exists(meta_path)) {
        g_skipped++;
        return;
    }
    int made = 0;
    int err = mkdir_p(rel, 0755, 0, 0, &made);
    if (err) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: mkdir %s failed: %s\n", rel, strerror(err));
        return;
    }
    // Keep the container root traversable by non-root daemons; data dirs are
    // world-writable because system users are added by MCM ACLs on real
    // migrations, which this owner seed bypassed.
    static const char *const dirs[] = {"Documents", "Library/Caches", "Library/Preferences", "tmp"};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        err = ensure_subdir(rel, dirs[i], 0, 0);
        if (err) {
            g_errors++;
            fprintf(stderr, "unixnu-systemgroup-init: mkdir %s/%s failed: %s\n", rel, dirs[i], strerror(err));
            return;
        }
    }
    if (strcmp(identifier, "systemgroup.com.apple.lsd.iconscache") == 0) {
        err = ensure_subdir(rel, "Library/Caches/com.apple.IconsCache", 0, 0);
        if (err) {
            g_errors++;
            fprintf(stderr, "unixnu-systemgroup-init: mkdir %s/Library/Caches/com.apple.IconsCache failed: %s\n", rel, strerror(err));
            return;
        }
    }
    err = write_metadata(meta_path, identifier, 0);
    if (err) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: metadata %s failed: %s\n", meta_path, strerror(err));
        return;
    }
    if (made) {
        g_created++;
        fprintf(stderr, "unixnu-systemgroup-init: created %s\n", rel);
    }
}

#ifdef UNIXNU_HOST_TEST
static int buf_contains(const char *buf, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    if (!n || len < n)
        return 0;
    for (size_t i = 0; i + n <= len; ++i) {
        if (buf[i] == needle[0] && memcmp(buf + i, needle, n) == 0)
            return 1;
    }
    return 0;
}

static void ensure_app_group(const char *identifier)
{
    char rel[MAX_PATH_LEN], meta_rel[MAX_PATH_LEN], meta_path[MAX_PATH_LEN];
    // If an existing app-group metadata plist already carries this identifier,
    // leave it untouched (binary plists store the identifier bytes literally).
    char base[MAX_PATH_LEN];
    if (path_join(base, sizeof base, "/private/var/mobile/Containers/Shared/AppGroup") == 0) {
        struct stat st;
        if (lstat(base, &st) == 0 && S_ISDIR(st.st_mode)) {
            DIR *dir = opendir(base);
            if (dir) {
                struct dirent *ent;
                while ((ent = readdir(dir)) != NULL) {
                    if (ent->d_name[0] == '.')
                        continue;
                    char full_meta[MAX_PATH_LEN];
                    if (snprintf(full_meta, sizeof full_meta,
                                 "%s/private/var/mobile/Containers/Shared/AppGroup/%s/.com.apple.mobile_container_manager.metadata.plist",
                                 g_root, ent->d_name) >= (int)sizeof full_meta)
                        continue;
                    int fd = open(full_meta, O_RDONLY);
                    if (fd < 0)
                        continue;
                    char buf[4096];
                    ssize_t n = read(fd, buf, sizeof buf);
                    close(fd);
                    if (n > 0 && buf_contains(buf, (size_t)n, identifier)) {
                        closedir(dir);
                        g_skipped++;
                        return;
                    }
                }
                closedir(dir);
            }
        }
    }

    CFUUIDRef uuid = CFUUIDCreate(kCFAllocatorDefault);
    CFStringRef cf_uuid = CFUUIDCreateString(kCFAllocatorDefault, uuid);
    if (!uuid || !cf_uuid) {
        if (uuid) CFRelease(uuid);
        if (cf_uuid) CFRelease(cf_uuid);
        g_errors++;
        return;
    }
    char uuid_buf[64];
    if (!CFStringGetCString(cf_uuid, uuid_buf, sizeof uuid_buf, kCFStringEncodingUTF8)) {
        CFRelease(uuid);
        CFRelease(cf_uuid);
        g_errors++;
        return;
    }
    CFRelease(uuid);
    CFRelease(cf_uuid);
    if (snprintf(rel, sizeof rel, "/private/var/mobile/Containers/Shared/AppGroup/%s", uuid_buf) >= (int)sizeof rel ||
        snprintf(meta_rel, sizeof meta_rel, "%s/.com.apple.mobile_container_manager.metadata.plist", rel) >= (int)sizeof meta_rel ||
        path_join(meta_path, sizeof meta_path, meta_rel) != 0) {
        g_errors++;
        return;
    }
    int err = mkdir_p("/private/var/mobile/Containers", 0755, MOBILE_UID, MOBILE_GID, NULL);
    if (!err) err = mkdir_p("/private/var/mobile/Containers/Shared", 0755, MOBILE_UID, MOBILE_GID, NULL);
    if (!err) err = mkdir_p("/private/var/mobile/Containers/Shared/AppGroup", 0755, MOBILE_UID, MOBILE_GID, NULL);
    if (!err) err = mkdir_p(rel, 0755, MOBILE_UID, MOBILE_GID, NULL);
    if (err) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: mkdir %s failed: %s\n", rel, strerror(err));
        return;
    }
    static const char *const dirs[] = {"Documents", "Library/Caches", "Library/Preferences", "tmp"};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        err = ensure_subdir(rel, dirs[i], MOBILE_UID, MOBILE_GID);
        if (err) {
            g_errors++;
            fprintf(stderr, "unixnu-systemgroup-init: mkdir %s/%s failed: %s\n", rel, dirs[i], strerror(err));
            return;
        }
    }
    err = write_metadata(meta_path, identifier, 1);
    if (err) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: metadata %s failed: %s\n", meta_path, strerror(err));
        return;
    }
    g_created++;
    fprintf(stderr, "unixnu-systemgroup-init: created app group %s (%s)\n", identifier, rel);
}
#endif

#ifndef UNIXNU_HOST_TEST
// Ask containermanagerd to create/look up one group container through its own
// XPC API.  This updates containermanagerd's class caches and produces real
// migration-equivalent metadata/xattrs; filesystem creation below is only a
// fallback if the SPI or its entitlement check is unavailable.
static int mcm_ensure_system_group(const char *identifier)
{
    uint64_t error = 1;
    void *result = container_create_or_lookup_system_group_paths(identifier, &error);
    if (result && error == 1)
        return 1;

    // Class 13 lookups through the group-identifier query as well as the
    // identifier query; either path can resolve or create the container.
    error = 1;
    char *path = container_system_group_path_for_identifier(NULL, identifier, &error);
    if (path && error == 1) {
        free(path);
        return 1;
    }
    if (path)
        free(path);
    error = 1;
    path = container_system_group_path_for_identifier(identifier, NULL, &error);
    if (path && error == 1) {
        free(path);
        return 1;
    }
    if (path)
        free(path);
    return 0;
}

static int mcm_ensure_app_group(const char *identifier)
{
    uint64_t error = 1;
    char *path = container_create_or_lookup_app_group_path_by_app_group_identifier(identifier, &error);
    if (!path || error != 1) {
        if (path)
            free(path);
        return 0;
    }
    free(path);
    return 1;
}
#endif

int main(void)
{
#ifdef UNIXNU_HOST_TEST
    const char *root = getenv("UNIXNU_SYSTEMGROUP_ROOT");
    if (!root || !root[0]) {
        fprintf(stderr, "unixnu-systemgroup-init host test: UNIXNU_SYSTEMGROUP_ROOT is required\n");
        return 2;
    }
    snprintf(g_host_root, sizeof g_host_root, "%s", root);
    size_t len = strlen(g_host_root);
    while (len > 1 && g_host_root[len - 1] == '/')
        g_host_root[--len] = 0;
    g_root = g_host_root;
#endif
    const size_t sys_count = sizeof kSystemGroups / sizeof kSystemGroups[0];
    const size_t app_count = sizeof kAppGroups / sizeof kAppGroups[0];
    int mcm_sys_ok[sizeof kSystemGroups / sizeof kSystemGroups[0]] = {0};
    int mcm_app_ok[sizeof kAppGroups / sizeof kAppGroups[0]] = {0};
    (void)mcm_sys_ok;
    (void)mcm_app_ok;

#ifndef UNIXNU_HOST_TEST
    // containermanagerd starts in parallel with launchd jobs; if no XPC
    // request has succeeded yet, wait up to ~14 s for its listener rather than
    // falling back to direct filesystem creation before it can see it.
    for (int attempt = 0; attempt < 15; ++attempt) {
        int progress = 0;
        for (size_t i = 0; i < sys_count; ++i) {
            if (!mcm_sys_ok[i] && mcm_ensure_system_group(kSystemGroups[i])) {
                mcm_sys_ok[i] = 1;
                progress++;
            }
        }
        for (size_t i = 0; i < app_count; ++i) {
            if (!mcm_app_ok[i] && mcm_ensure_app_group(kAppGroups[i])) {
                mcm_app_ok[i] = 1;
                progress++;
            }
        }
        int remaining = 0, total_ok = 0;
        for (size_t i = 0; i < sys_count; ++i) {
            remaining += !mcm_sys_ok[i];
            total_ok += mcm_sys_ok[i];
        }
        for (size_t i = 0; i < app_count; ++i) {
            remaining += !mcm_app_ok[i];
            total_ok += mcm_app_ok[i];
        }
        if (!remaining)
            break;
        if (total_ok == 0) {
            if (attempt == 14)
                break;
            sleep(1);
            continue;
        }
        if (progress == 0 && attempt > 0)
            break;
        if (progress > 0)
            sleep(1);
    }
#endif

    // Parent directories (root-owned).
    int err = mkdir_p("/private/var/containers/Shared/SystemGroup", 0755, 0, 0, NULL);
    if (err) {
        g_errors++;
        fprintf(stderr, "unixnu-systemgroup-init: SystemGroup parent failed: %s\n", strerror(err));
        return 1;
    }
    for (size_t i = 0; i < sys_count; ++i) {
        if (!mcm_sys_ok[i])
            ensure_system_group(kSystemGroups[i]);
    }
#ifdef UNIXNU_HOST_TEST
    for (size_t i = 0; i < app_count; ++i)
        ensure_app_group(kAppGroups[i]);
#endif

#ifndef UNIXNU_HOST_TEST
    // If direct fallback had to create anything, give containermanagerd one
    // last chance to register it (some query paths resync the class cache on a
    // miss; no sleep here because the daemon is already running by now).
    for (size_t i = 0; i < sys_count; ++i) {
        if (!mcm_sys_ok[i] && mcm_ensure_system_group(kSystemGroups[i]))
            mcm_sys_ok[i] = 1;
    }
    for (size_t i = 0; i < app_count; ++i) {
        if (!mcm_app_ok[i] && mcm_ensure_app_group(kAppGroups[i]))
            mcm_app_ok[i] = 1;
    }
    int mcm_sys_total = 0, mcm_app_total = 0;
    for (size_t i = 0; i < sys_count; ++i)
        mcm_sys_total += mcm_sys_ok[i];
    for (size_t i = 0; i < app_count; ++i)
        mcm_app_total += mcm_app_ok[i];
    fprintf(stderr, "unixnu-systemgroup-init: mcm system=%d/%zu app=%d/%zu\n",
            mcm_sys_total, sys_count, mcm_app_total, app_count);
#ifndef UNIXNU_HOST_TEST
    // App-group containers are UUID-named and their metadata plist write is
    // denied by System Policy outside a containermanagerd-created container.
    // Never scan/open unrelated AppGroup UUIDs or create filesystem
    // fallbacks for app groups; log MCM failures once instead (no denial
    // flood and no orphan UUID directories).
    for (size_t i = 0; i < app_count; ++i) {
        if (!mcm_app_ok[i]) {
            fprintf(stderr, "unixnu-systemgroup-init: MCM did not create app group %s; leaving to containermanagerd\n", kAppGroups[i]);
            g_errors++;
        }
    }
#endif
#else
    (void)mcm_sys_ok;
    (void)mcm_app_ok;
#endif

    fprintf(stderr, "unixnu-systemgroup-init: done created=%d skipped=%d errors=%d sys_ids=%zu app_ids=%zu\n",
            g_created, g_skipped, g_errors, sys_count, app_count);
    return g_errors ? 1 : 0;
}
