// Virtual File System Driver (vfs.c)
// Copyright (C) 2025-2026 Skye310 (Galaxy Computing)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <kernel/devcfg.h>
#ifdef VFS

#include <kernel/vfs.h>
#include <kernel/liballoc.h>
#include <kernel/sched.h>
#include <kernel/obj.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <errno.h>

#define DEFAULT_BLOCKDEVICES_SIZE 512
#define DEFAULT_MOUNTPOINTS_SIZE 32

static int vfs_fd_is_open(int fd) {
    return fd >= 0 && fd < currentps->openfiles_loc;
}

struct vfs_block_device *vfs_blockdevices;
uint32_t vfs_last_blockdevice;
uint32_t blockdevices_size;

struct vfs_mount_point **vfs_mountpoints;
uint32_t vfs_last_mountpoint;
static uint32_t mountpoints_size;

struct vfs_fs_driver **vfs_fsdrivers;
uint32_t vfs_fsdrivers_loc;
uint32_t vfs_fsdrivers_size;

static int vfs_path_volume(const char* path, char* volume, size_t size) {
    if (path == NULL || size == 0) return 0;

    for (size_t i = 0; i < size; i++) {
        char c = path[i];
        if (c == '\0') return 0; // no volume separator
        if (c == ':') {
            volume[i] = '\0';
            return 1;
        }
        volume[i] = c;
    }
    return 0; // volume name is too long
}

struct vfs_mount_point *vfs_find_mount_point_by_name(const char* name) {
    if (name == NULL) return NULL;

    for (uint32_t i = 0; i < vfs_last_mountpoint; i++) {
        struct vfs_mount_point* mountpoint = vfs_mountpoints[i];
        if (mountpoint != NULL && !strcmp(mountpoint->name, name)) {
            return mountpoint;
        }
    }
    return NULL;
}

struct vfs_mount_point *vfs_find_mount_point_by_path(const char* path) {
    char volume[17];
    if (!vfs_path_volume(path, volume, sizeof(volume))) return NULL;
    return vfs_find_mount_point_by_name(volume);
}

struct vfs_mount_point *vfs_register_mount_point(struct vfs_mount_point* mountpoint) {
    if (mountpoint == NULL) return NULL;

    uint32_t id = __sync_fetch_and_add(&vfs_last_mountpoint, 1);
    if (id >= mountpoints_size) {
        uint32_t new_size = mountpoints_size + DEFAULT_MOUNTPOINTS_SIZE;
        struct vfs_mount_point **grown = krealloc(vfs_mountpoints, sizeof(struct vfs_mount_point*) * new_size);
        if (grown == NULL) {
            __sync_sub_and_fetch(&vfs_last_mountpoint, 1);
            return NULL;
        }
        vfs_mountpoints = grown;
        mountpoints_size = new_size;
    }
    vfs_mountpoints[id] = mountpoint;
    return mountpoint;
}

struct vfs_mount_point *vfs_get_mount_info(uint32_t mountid) {
    if (mountid >= vfs_last_mountpoint) return NULL;
    return vfs_mountpoints[mountid];
}

struct vfs_block_device *vfs_find_block_device_by_path(const char* path) {
    struct vfs_mount_point *mountpoint = vfs_find_mount_point_by_path(path);
    if (mountpoint == NULL) return NULL;
    return mountpoint->blockdevice;
}

struct vfs_block_device *vfs_get_block_device(uint32_t id) {
    if (id >= vfs_last_blockdevice) return NULL; // this block device doesn't exist
    return &vfs_blockdevices[id];
}

struct vfs_block_device *vfs_find_block_device_by_name(const char* name) {
    if (name == NULL) return NULL;
    for (uint32_t i = 0; i < vfs_last_blockdevice; i++) {
        if (vfs_blockdevices[i].name != NULL && !strcmp(vfs_blockdevices[i].name, name)) {
            return &vfs_blockdevices[i];
        }
    }
    return NULL;
}

void vfs_append_directory(struct vfs_directory* parent, struct vfs_directory* child) {
    if (parent->directories_size <= parent->directories_len) {
        parent->directories_size += 32;
        parent->directories = (struct vfs_directory**)krealloc(parent->directories, sizeof(struct vfs_directory**) * parent->directories_size);
    }
    parent->directories[parent->directories_len] = child;
    parent->directories_len++;
}

void vfs_append_directory_file(struct vfs_directory* parent, struct vfs_file* child) {
    if (parent->files_size <= parent->files_len) {
        parent->files_size += 32;
        parent->files = (struct vfs_file**)krealloc(parent->files, sizeof(struct vfs_file**) * parent->files_size);
    }
    parent->files[parent->files_len] = child;
    parent->files_len++;
}

uint32_t vfs_register_blockdevice(struct vfs_block_device *newblockdevice) {
    // need to do this weird thing or else two of these calls running at the same time would cause scary implosion of both block devices
    __sync_fetch_and_add(&vfs_last_blockdevice, 1);

    if (vfs_last_blockdevice-1 >= blockdevices_size) {
        vfs_blockdevices = (struct vfs_block_device*)krealloc((void*)vfs_blockdevices, sizeof(struct vfs_block_device) * (blockdevices_size+DEFAULT_BLOCKDEVICES_SIZE));
        blockdevices_size = blockdevices_size+DEFAULT_BLOCKDEVICES_SIZE;
    }

    memcpy(&vfs_blockdevices[vfs_last_blockdevice-1], newblockdevice, sizeof(struct vfs_block_device));
    vfs_blockdevices[vfs_last_blockdevice-1].id = vfs_last_blockdevice;
    
    obj_bmap(obj_create(0, 0, vfs_blockdevices[vfs_last_blockdevice-1].name, NULL), vfs_blockdevices[vfs_last_blockdevice-1].name);
    return vfs_last_blockdevice-1;
}

struct vfs_mount_point *vfs_mount_direct(struct vfs_block_device *blockdevice, const struct vfs_mount_point *mp) {
    if (mp == NULL) return NULL;

    struct vfs_mount_point *mountpoint = (struct vfs_mount_point*)kmalloc(sizeof(struct vfs_mount_point));
    if (mountpoint == NULL) return NULL;
    memcpy(mountpoint, mp, sizeof(struct vfs_mount_point));
    mountpoint->blockdevice = blockdevice;

    if (blockdevice != NULL) {
        blockdevice->mountpoint = mountpoint;
        blockdevice->mounted = 1;
    }
    return vfs_register_mount_point(mountpoint);
}

struct vfs_mount_point *vfs_mount(struct vfs_block_device *blockdevice, const struct vfs_fs_driver *fsdriver, const bool rw, const char* name) {
    if (fsdriver == NULL || fsdriver->mount == NULL || name == NULL) return NULL;

    struct vfs_mount_point *mountpoint = fsdriver->mount(blockdevice, rw);
    if (mountpoint == NULL) return NULL;

    mountpoint->blockdevice = blockdevice;
    mountpoint->fsdriver = (struct vfs_fs_driver*)fsdriver;
    strncpy(mountpoint->name, name, 16);
    mountpoint->name[16] = '\0';

    if (blockdevice != NULL) {
        blockdevice->mountpoint = mountpoint;
        blockdevice->mounted = 1;
    }
    return vfs_register_mount_point(mountpoint);
}

struct vfs_mount_point *vfs_mount_nodev(const struct vfs_fs_driver *fsdriver, const bool rw, const char* name) {
    return vfs_mount(NULL, fsdriver, rw, name);
}

struct vfs_mount_point *vfs_mount_by_id(uint32_t blockdevice, const struct vfs_fs_driver *fsdriver, const bool rw, const char* name) {
    struct vfs_block_device *device = vfs_get_block_device(blockdevice);
    if (device == NULL) return NULL;
    return vfs_mount(device, fsdriver, rw, name);
}

struct vfs_fs_driver *vfs_detect_fs(struct vfs_block_device *blockdevice) {
    for (uint32_t i = 0; i < vfs_fsdrivers_loc; i++) {
        if (vfs_fsdrivers[i]->isvalid(blockdevice)) {
            return vfs_fsdrivers[i];
        }
    }
    return NULL;
}

uint32_t vfs_register_fsdriver(struct vfs_fs_driver *fsdriver) {
    // need to do this weird thing or else two of these calls running at the same time could cause scary implosion of both fs driver pointers
    __sync_fetch_and_add(&vfs_fsdrivers_loc, 1);

    if (vfs_fsdrivers_loc-1 >= vfs_fsdrivers_size) {
        vfs_fsdrivers = (struct vfs_fs_driver**)krealloc((void*)vfs_fsdrivers, sizeof(struct vfs_fs_driver*) * (vfs_fsdrivers_size + 32));
        vfs_fsdrivers_size = vfs_fsdrivers_size + 32;
    }
    vfs_fsdrivers[vfs_fsdrivers_loc-1] = fsdriver;
    return vfs_fsdrivers_loc-1;
}

struct vfs_file *vfs_find_file(const char *path) {
    if (path == NULL) return NULL;

    char *pathdupao = strdup(path);
    char *colon = strchr(pathdupao, ':');
    if (colon == NULL) {
        kfree(pathdupao);
        return NULL;
    }
    char *pathdupa = colon + 1;
    char *last_slash = strrchr(pathdupa, '/');
    char *entry = last_slash ? (last_slash + 1) : pathdupa;

    struct vfs_file *found = NULL;
    char* pathdupbo = strdup(path);

    char *last_delim = strrchr(pathdupbo, '/');
    if (last_delim != NULL) {
        *last_delim = '\0'; 
    } else {
        last_delim = strrchr(pathdupbo, ':');
        if (last_delim != NULL) {
            last_delim[1] = '\0';
        }
    }

    struct vfs_directory *searchdir = vfs_find_directory(pathdupbo);
    if (searchdir != NULL) {
        for (uint32_t i = 0; i < searchdir->files_len; i++) {
            if (!strcmp(searchdir->files[i]->name, entry)) {
                found = searchdir->files[i];
            }
        }
    }

    kfree(pathdupao);
    kfree(pathdupbo);
    return found;
}

struct vfs_directory *vfs_find_directory(const char *path) {
    struct vfs_mount_point *mountpoint = vfs_find_mount_point_by_path(path);
    if (mountpoint == NULL || mountpoint->root == NULL) return NULL;

    char *pathdup = strdup(path);

    char *strptr = NULL;
    strtok_r(pathdup, ":", &strptr); // this is just to get rid of the volume identifier

    char *entry = strtok_r(NULL, "/", &strptr);
    struct vfs_directory *searchdir = mountpoint->root;
    int set = 0;

    while (entry != NULL) {
        set = 0;
        for (uint32_t i = 0; i < searchdir->directories_len; i++) {
            if (!strcmp(searchdir->directories[i]->name, entry)) {
                searchdir = searchdir->directories[i];
                set = 1;
            }
        }
        if (!strcmp(entry, "..")) {
            if (searchdir->parent != NULL) {
                searchdir = searchdir->parent;
                set = 1;
            } else {
                // tried to get parent of root directory
                searchdir = NULL;
                break;
            }
        }
        if (!strcmp(entry, ".")) {
            set = 1;
        }
        entry = strtok_r(NULL, "/", &strptr);
        if ((entry == NULL) && (set == 0)) {
            searchdir = NULL; // we didn't find the directory on the last entry in the path, so it doesn't exist
        }
    }

    kfree(pathdup);
    return searchdir;
}

size_t vfs_get_path_directory(struct vfs_directory* dir, char* dst, size_t size) {
    if (dir == NULL || dst == NULL || size == 0) return -1;

    char* wstring = kmalloc(size);
    char* wstringb = kmalloc(size);
    if (wstring == NULL || wstringb == NULL) {
        kfree(wstring);
        kfree(wstringb);
        return -1;
    }
    wstring[0] = '\0';

    struct vfs_directory* currdir = dir;
    while (currdir->parent != NULL) {
        size_t cur_len = strlen(wstring);
        size_t name_len = strlen(currdir->name);
        // room for name, '/' and terminator
        if (cur_len + name_len + 2 > size) {
            kfree(wstring);
            kfree(wstringb);
            return -1;
        }
        if (cur_len != 0) {
            size_t total = name_len + 1 + cur_len;
            memcpy(wstringb, currdir->name, name_len);
            wstringb[name_len] = '/';
            memcpy(&wstringb[name_len + 1], wstring, cur_len);
            wstringb[total] = '\0';
            memcpy(wstring, wstringb, total + 1);
        } else {
            memcpy(wstring, currdir->name, name_len);
            wstring[name_len] = '\0';
        }
        currdir = currdir->parent;
    }

    size_t vol_len = strlen(dir->volume->name);
    size_t path_len = strlen(wstring);
    size_t total = vol_len + 1 + path_len;
    if (total + 1 > size) {
        kfree(wstring);
        kfree(wstringb);
        return -1;
    }

    memcpy(dst, dir->volume->name, vol_len);
    dst[vol_len] = ':';
    memcpy(&dst[vol_len + 1], wstring, path_len);
    dst[total] = '\0';

    kfree(wstring);
    kfree(wstringb);
    return total;
}

char *vfs_file_name(int fd) {
    if (!vfs_fd_is_open(fd) || currentps->openfiles[fd] == NULL) return NULL;
    return currentps->openfiles[fd]->file->name;
}

struct vfs_file *vfs_create_file(const char *path) {
    struct vfs_mount_point *mountpoint = vfs_find_mount_point_by_path(path);
    if (mountpoint == NULL || mountpoint->fsdriver == NULL || mountpoint->fsdriver->createfile == NULL) return NULL;
    return mountpoint->fsdriver->createfile(mountpoint, path);
}

struct vfs_directory *vfs_create_directory(const char *path) {
    struct vfs_mount_point *mountpoint = vfs_find_mount_point_by_path(path);
    if (mountpoint == NULL || mountpoint->fsdriver == NULL || mountpoint->fsdriver->createdirectory == NULL) return NULL;
    return mountpoint->fsdriver->createdirectory(mountpoint, path);
}

int vfs_open(const char *path, int flags, ...) {
    struct vfs_mount_point *mountpoint = vfs_find_mount_point_by_path(path);
    if (mountpoint == NULL) return -ENOENT;

    struct vfs_file *vfsfile = vfs_find_file(path);
    if (vfsfile == NULL) return -ENOENT;
    struct vfs_file_open *vfsopenfile = kmalloc(sizeof(struct vfs_file_open));
    vfsopenfile->file = vfsfile;
    vfsopenfile->fsdriver = vfsfile->volume->fsdriver;
    vfsopenfile->flags = flags;

    if (flags & VFS_FILE_MODE_APPEND) {
        vfsopenfile->loc = vfsfile->size;
    } else {
        vfsopenfile->loc = 0;
    }
    
    vfsfile->open++;

    if (currentps->openfiles_loc >= currentps->openfiles_size) {
        currentps->openfiles = (struct vfs_file_open**)krealloc((void*)currentps->openfiles, sizeof(struct vfs_file_open*) * (currentps->openfiles_size + 32));
        currentps->openfiles_size = currentps->openfiles_size + 32;
    }

    currentps->openfiles[currentps->openfiles_loc] = vfsopenfile;
    vfsopenfile->id = currentps->openfiles_loc;
    currentps->openfiles_loc++;

    return currentps->openfiles_loc - 1;
}

int vfs_close(int fd) {
    if (!vfs_fd_is_open(fd)) return -EBADF;
    if (currentps->openfiles[fd] == NULL) return -EBADF;

    struct vfs_file_open* openfile = currentps->openfiles[fd];
    openfile->file->open--;
    if (openfile->fsdriver != NULL && openfile->fsdriver->closefile != NULL) {
        openfile->fsdriver->closefile(openfile->file);
    }
    kfree(openfile);
    currentps->openfiles[fd] = NULL;
    return 0;
}

uint32_t vfs_read_blocks(unsigned char *dest, const struct vfs_block_device *blockdevice, const uint32_t blocks, const uint32_t index) {
    uint32_t bytesread = 0;
    for (unsigned int i = 0; i < blocks; i++) {
        bytesread += blockdevice->block(dest+(i*blockdevice->blocksize), blockdevice, 0, i+index);
    }
    return bytesread;
} 

uint32_t vfs_write_blocks(unsigned char *data, const struct vfs_block_device *blockdevice, const uint32_t blocks, const uint32_t index) {
    uint32_t byteswritten = 0;
    for (unsigned int i = 0; i < blocks; i++) {
        byteswritten += blockdevice->block(data+(i*blockdevice->blocksize), blockdevice, 1, i+index);
    }
    return byteswritten;
} 

ssize_t vfs_read(int fd, void *buf, size_t count) {
    if (!vfs_fd_is_open(fd)) return -EBADF;
    if (currentps->openfiles[fd] == NULL) return -EBADF;

    ssize_t bytesread = currentps->openfiles[fd]->fsdriver->accessfile(currentps->openfiles[fd]->file->volume->blockdevice, false, currentps->openfiles[fd]->file, buf, count, currentps->openfiles[fd]->loc);
    currentps->openfiles[fd]->loc += bytesread;
    return bytesread;
}

unsigned char *vfs_read_file_k(char *path, uint32_t *out_size) {
    struct vfs_file *file = vfs_find_file(path);
    if (file == NULL) { return NULL; }
    unsigned char *buf = kmalloc(file->size);
    *out_size = file->size;

    file->volume->fsdriver->accessfile(file->volume->blockdevice, false, file, buf, file->size, 0);

    return buf;
}

ssize_t vfs_write(int fd, const void *buf, size_t count) {
    if (!vfs_fd_is_open(fd)) return -EBADF;
    if (currentps->openfiles[fd] == NULL) return -EBADF;

    ssize_t bytesread = currentps->openfiles[fd]->fsdriver->accessfile(currentps->openfiles[fd]->file->volume->blockdevice, true, currentps->openfiles[fd]->file, (void*)buf, count, currentps->openfiles[fd]->loc);
    currentps->openfiles[fd]->loc += bytesread;
    return bytesread;
}

int vfs_fstat(int fd, struct stat *statbuf) {
    if (!vfs_fd_is_open(fd)) return -EBADF;
    if (currentps->openfiles[fd] == NULL) return -EBADF;

    // todo: implement the rest of the struct
    struct vfs_block_device *blockdevice = currentps->openfiles[fd]->file->volume->blockdevice;
    uint32_t blocksize = blockdevice == NULL ? 1 : blockdevice->blocksize;
    statbuf->st_size = currentps->openfiles[fd]->file->size;
    statbuf->st_blksize = blocksize;
    statbuf->st_blocks = statbuf->st_size / blocksize;
    if (blockdevice != NULL || statbuf->st_size % blocksize) statbuf->st_blocks++;
    return 0;
}

int vfs_size(int fd) {
    if (!vfs_fd_is_open(fd)) return -EBADF;
    if (currentps->openfiles[fd] == NULL) return -EBADF;
    return currentps->openfiles[fd]->file->size;
}

void vfs_init(void) {
    vfs_blockdevices = (struct vfs_block_device*)kmalloc(sizeof(struct vfs_block_device) * DEFAULT_BLOCKDEVICES_SIZE);
    blockdevices_size = DEFAULT_BLOCKDEVICES_SIZE;
    vfs_last_blockdevice = 0;

    vfs_mountpoints = (struct vfs_mount_point**)kmalloc(sizeof(struct vfs_mount_point*) * DEFAULT_MOUNTPOINTS_SIZE);
    mountpoints_size = DEFAULT_MOUNTPOINTS_SIZE;
    vfs_last_mountpoint = 0;

    vfs_fsdrivers = (struct vfs_fs_driver**)kmalloc(sizeof(struct vfs_fsdriver*) * 32);
    vfs_fsdrivers_size = 32;
    vfs_fsdrivers_loc = 0;
}

#endif
