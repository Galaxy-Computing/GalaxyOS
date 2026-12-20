// Object FS Driver (objfs.c)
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

#include <kernel/obj.h>
#include <kernel/vfs.h>
#include <kernel/liballoc.h>
#include <errno.h>
#include <string.h>

struct vfs_mount_point* objfsmp = NULL;

struct vfs_mount_point *objfs_attempt_mount(struct vfs_block_device* blockdevice, const bool rw);
FILE* objfs_getfile(struct vfs_mount_point* mountpoint, const bool write, struct vfs_file* file);
ssize_t objfs_accessfile(struct vfs_block_device* blockdevice, const bool write, struct vfs_file *descriptor, unsigned char* buffer, const size_t len, const size_t loc);
struct vfs_file *objfs_createfile(struct vfs_mount_point* mountpoint, const char* path);
struct vfs_directory *objfs_createdirectory(struct vfs_mount_point* mountpoint, const char* path);
void objfs_closefile(struct vfs_file* file);
int objfs_isvalid(struct vfs_block_device *blockdevice);

struct vfs_fs_driver objfs_vfsdrvinfo = {
    .mount           = &objfs_attempt_mount,
    .accessfile      = &objfs_accessfile,
    .createfile      = &objfs_createfile,
    .createdirectory = &objfs_createdirectory,
    .closefile       = &objfs_closefile,
    .isvalid         = &objfs_isvalid,
    .name = "OBJFS"
};

// stubs for VFS functions
int objfs_isvalid(struct vfs_block_device *blockdevice) {
    return 0;
}

struct vfs_mount_point *objfs_attempt_mount(struct vfs_block_device* blockdevice, const bool rw) {
    return NULL;
}

struct vfs_file *objfs_createfile(struct vfs_mount_point* mountpoint, const char* path) {
    return NULL; // you should create an object with the object manager instead
}

struct vfs_directory *objfs_createdirectory(struct vfs_mount_point* mountpoint, const char* path) {
    return NULL; // why
}
// end stubs

ssize_t objfs_accessfile(struct vfs_block_device* blockdevice, const bool write, struct vfs_file *descriptor, unsigned char* buffer, const size_t len, const size_t loc) {
    if (write) return obj_write(descriptor->id, buffer, len, loc);
    return obj_read(descriptor->id, buffer, len, loc);
}

// keep file structs alive while descriptors reference them; a removed file has parent == NULL
void objfs_closefile(struct vfs_file* file) {
    if (file == NULL || file->open != 0 || file->parent != NULL) return;

    struct vfs_mount_point* mp = file->volume;
    if (mp != NULL && mp->root != NULL) {
        for (uint32_t i = 0; i < mp->root->files_size; i++) {
            if (mp->root->files[i] == file) {
                mp->root->files[i] = NULL;
                break;
            }
        }
    }
    if (file->name != NULL) kfree(file->name);
    kfree(file);
}

int objfs_rebuild(struct vfs_mount_point* mp) {
    if (mp == NULL || mp->root == NULL) return -EINVAL;
    struct vfs_directory* root = mp->root;

    if (root->files_size < k_objects_count) {
        uint32_t size = root->files_size;
        while (size < k_objects_count) size *= 2;
        struct vfs_file** grown = krealloc(root->files, sizeof(struct vfs_file*) * size);
        if (grown == NULL) return -ENOMEM;
        for (uint32_t i = root->files_size; i < size; i++) grown[i] = NULL;
        root->files = grown;
        root->files_size = size;
    }

    for (size_t i = k_objects_count; i < root->files_size; i++) {
        if (root->files[i] != NULL) root->files[i]->parent = NULL;
    }

    for (size_t i = 0; i < k_objects_count; i++) {
        struct kernel_object* object = k_objects[i];
        struct vfs_file* objfile = root->files[i];
        if (objfile == NULL) {
            objfile = kmalloc(sizeof(struct vfs_file));
            if (objfile == NULL) return -ENOMEM;
            objfile->name = NULL;
            objfile->open = 0;
            root->files[i] = objfile;
        }
        if (objfile->name == NULL || strcmp(objfile->name, object->name)) {
            char* name = strdup(object->name);
            if (name == NULL) return -ENOMEM;
            if (objfile->name != NULL) kfree(objfile->name);
            objfile->name = name;
        }

        struct vfs_block_device* bdev = NULL;
        if (object->flags & OBJECT_FLAG_BMAPPED) bdev = vfs_get_block_device(object->bmap);
        objfile->id = (uint32_t)i;
        objfile->parent = root;
        objfile->volume = mp;
        objfile->size = bdev == NULL ? 0 : bdev->blocks * bdev->blocksize;
        objfile->created_time = 0;
        objfile->modified_time = 0;
        objfile->attributes = 0;
    }
    root->files_len = (uint32_t)k_objects_count;
    return 0;
}

int objfs_create(char* name) {
    struct vfs_directory* root = kmalloc(sizeof(struct vfs_directory));
    if (root == NULL) return -ENOMEM;
    root->files_size = 8;
    root->files = kmalloc(sizeof(struct vfs_file*) * root->files_size);
    if (root->files == NULL) {
        kfree(root);
        return -ENOMEM;
    }
    for (uint32_t i = 0; i < root->files_size; i++) root->files[i] = NULL;
    root->files_len = 0;
    root->directories = NULL;
    root->directories_size = 0;
    root->directories_len = 0;
    root->name = NULL;
    root->parent = NULL;
    root->attributes = 0;

    struct vfs_mount_point* mp = kmalloc(sizeof(struct vfs_mount_point));
    if (mp == NULL) {
        kfree(root->files);
        kfree(root);
        return -ENOMEM;
    }
    strncpy(mp->name, name, 16);
    mp->name[16] = '\0';
    mp->blockdevice = NULL;
    mp->fsdriver = &objfs_vfsdrvinfo;
    mp->root = root;
    mp->rw = 1;
    root->volume = mp;

    objfsmp = mp;
    vfs_register_mount_point(mp);
    return objfs_rebuild(mp);
}
