#include "lv_fs_storage.h"
#include "lvgl.h"
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>

static lv_fs_drv_t s_drv;

typedef struct { DIR *dir; char base[256]; } dpf_dir_t;

static bool fs_ready(lv_fs_drv_t *drv)
{
    (void)drv;
    return true;
}

static void *fs_open(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    (void)drv;
    if (!path || mode != LV_FS_MODE_RD) return NULL;
    return fopen(path, "rb");
}

static lv_fs_res_t fs_close(lv_fs_drv_t *drv, void *file)
{
    (void)drv;
    if (!file) return LV_FS_RES_INV_PARAM;
    fclose((FILE *)file);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_read(lv_fs_drv_t *drv, void *file, void *buf,
                           uint32_t bytes_to_read, uint32_t *bytes_read)
{
    (void)drv;
    if (!file || !buf || !bytes_read) return LV_FS_RES_INV_PARAM;
    *bytes_read = (uint32_t)fread(buf, 1, bytes_to_read, (FILE *)file);
    return ferror((FILE *)file) ? LV_FS_RES_HW_ERR : LV_FS_RES_OK;
}

static lv_fs_res_t fs_write(lv_fs_drv_t *drv, void *file, const void *buf,
                            uint32_t bytes_to_write, uint32_t *bytes_written)
{
    (void)drv; (void)file; (void)buf; (void)bytes_to_write;
    if (bytes_written) *bytes_written = 0;
    return LV_FS_RES_DENIED;
}

static lv_fs_res_t fs_seek(lv_fs_drv_t *drv, void *file, uint32_t pos, lv_fs_whence_t whence)
{
    (void)drv;
    if (!file) return LV_FS_RES_INV_PARAM;
    int origin = SEEK_SET;
    if (whence == LV_FS_SEEK_CUR) origin = SEEK_CUR;
    else if (whence == LV_FS_SEEK_END) origin = SEEK_END;
    return fseek((FILE *)file, (long)pos, origin) == 0 ? LV_FS_RES_OK : LV_FS_RES_HW_ERR;
}

static lv_fs_res_t fs_tell(lv_fs_drv_t *drv, void *file, uint32_t *pos)
{
    (void)drv;
    if (!file || !pos) return LV_FS_RES_INV_PARAM;
    long p = ftell((FILE *)file);
    if (p < 0) return LV_FS_RES_HW_ERR;
    *pos = (uint32_t)p;
    return LV_FS_RES_OK;
}

static void *fs_dir_open(lv_fs_drv_t *drv, const char *path)
{
    (void)drv;
    if (!path) return NULL;
    dpf_dir_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->dir = opendir(path);
    if (!d->dir) { free(d); return NULL; }
    strlcpy(d->base, path, sizeof(d->base));
    return d;
}

static lv_fs_res_t fs_dir_read(lv_fs_drv_t *drv, void *dir, char *fn, uint32_t fn_len)
{
    (void)drv;
    if (!dir || !fn || fn_len == 0) return LV_FS_RES_INV_PARAM;
    dpf_dir_t *d = (dpf_dir_t *)dir;
    struct dirent *entry;
    fn[0] = '\0';
    while ((entry = readdir(d->dir)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char full[512];
        struct stat st;
        snprintf(full, sizeof(full), "%s/%s", d->base, entry->d_name);
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(fn, fn_len, "/%s", entry->d_name);
        } else {
            strlcpy(fn, entry->d_name, fn_len);
        }
        return LV_FS_RES_OK;
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_dir_close(lv_fs_drv_t *drv, void *dir)
{
    (void)drv;
    if (!dir) return LV_FS_RES_INV_PARAM;
    dpf_dir_t *d = (dpf_dir_t *)dir;
    closedir(d->dir);
    free(d);
    return LV_FS_RES_OK;
}

void lv_fs_storage_register(void)
{
    lv_fs_drv_init(&s_drv);
    s_drv.letter = 'S';
    s_drv.cache_size = 32 * 1024;
    s_drv.ready_cb = fs_ready;
    s_drv.open_cb = fs_open;
    s_drv.close_cb = fs_close;
    s_drv.read_cb = fs_read;
    s_drv.write_cb = fs_write;
    s_drv.seek_cb = fs_seek;
    s_drv.tell_cb = fs_tell;
    s_drv.dir_open_cb = fs_dir_open;
    s_drv.dir_read_cb = fs_dir_read;
    s_drv.dir_close_cb = fs_dir_close;
    lv_fs_drv_register(&s_drv);
}
