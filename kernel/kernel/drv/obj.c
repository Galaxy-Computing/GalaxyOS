// Object Manager (obj.c)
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
#include <kernel/interface.h>
#include <kernel/liballoc.h>
#include <kernel/sched.h>
#include <errno.h>
#include <string.h>

#define OBJECT_INITIAL_CAPACITY 32

struct kernel_object** k_objects;

size_t k_objects_count;
size_t objects_capacity;

static int obj_index_valid(int index) {
    return index >= 0 && (size_t)index < k_objects_count;
}

static int obj_grow(size_t needed) {
    if (k_objects == NULL) {
        k_objects = kmalloc(sizeof(struct kernel_object*) * OBJECT_INITIAL_CAPACITY);
        if (k_objects == NULL) return -ENOMEM;
        objects_capacity = OBJECT_INITIAL_CAPACITY;
    }
    if (needed <= objects_capacity) return 0;

    size_t capacity = objects_capacity;
    while (capacity < needed) {
        if (capacity > (SIZE_MAX / 2) / sizeof(struct kernel_object*)) return -ENOSPC;
        capacity *= 2;
    }
    struct kernel_object** grown = krealloc(k_objects, sizeof(struct kernel_object*) * capacity);
    if (grown == NULL) return -ENOMEM;
    k_objects = grown;
    objects_capacity = capacity;
    return 0;
}

int obj_create(int creator, int flags, char* name, obj_callback callback) {
    if (name == NULL) return -EINVAL;
    if (k_objects_count >= INT32_MAX) return -ENOSPC;

    int ret = obj_grow(k_objects_count + 1);
    if (ret < 0) return ret;

    struct kernel_object* object = kmalloc(sizeof(struct kernel_object));
    if (object == NULL) return -ENOMEM;
    object->name = strdup(name);
    if (object->name == NULL) {
        kfree(object);
        return -ENOMEM;
    }

    object->creator = creator;
    object->flags = flags & ~(OBJECT_FLAG_IMAPPED | OBJECT_FLAG_BMAPPED);
    object->imap = NULL;
    object->bmap = 0;
    object->callback = callback;
    k_objects[k_objects_count] = object;
    int index = (int)k_objects_count++;
    if (objfsmp) {
        objfs_rebuild(objfsmp);
    }
    return index;
}

int obj_imap(int index, char* intfname) {
    if (!obj_index_valid(index) || intfname == NULL) return -EINVAL;
    struct kernel_object* object = k_objects[index];
    if (object->flags & (OBJECT_FLAG_IMAPPED | OBJECT_FLAG_BMAPPED)) return -EEXIST;

    char* name = strdup(intfname);
    if (name == NULL) return -ENOMEM;
    object->imap = name;
    object->flags |= OBJECT_FLAG_IMAPPED;
    return 0;
}

int obj_bmap(int index, char* bdname) {
    if (!obj_index_valid(index) || bdname == NULL) return -EINVAL;
    struct kernel_object* object = k_objects[index];
    if (object->flags & (OBJECT_FLAG_IMAPPED | OBJECT_FLAG_BMAPPED)) return -EEXIST;

    struct vfs_block_device* device = vfs_find_block_device_by_name(bdname);
    if (device == NULL) return -ENOENT;
    object->bmap = (uint32_t)(device - vfs_blockdevices);
    object->flags |= OBJECT_FLAG_BMAPPED;
    return 0;
}

int obj_delete(int index) {
    if (!obj_index_valid(index)) return -EINVAL;

    struct kernel_object* object = k_objects[index];
    if (object->name != NULL) kfree(object->name);
    if (object->imap != NULL) kfree(object->imap);
    kfree(object);

    for (size_t i = (size_t)index + 1; i < k_objects_count; i++) {
        k_objects[i - 1] = k_objects[i];
    }
    k_objects_count--;
    k_objects[k_objects_count] = NULL;
    if (objfsmp) {
        objfs_rebuild(objfsmp);
    }
    return 0;
}

int obj_find(char* name) {
    if (name == NULL) return -EINVAL;
    for (size_t i = 0; i < k_objects_count; i++) {
        if (!strcmp(k_objects[i]->name, name)) return (int)i;
    }
    return -ENOENT;
}

static int obj_block_io(struct kernel_object* object, void* data, size_t size, uint32_t loc, int write) {
    struct vfs_block_device* device = vfs_get_block_device(object->bmap);
    if (device == NULL || device->blocksize == 0) return -EINVAL;
    if (size == 0) return 0;

    size_t offset = loc % device->blocksize;
    if (size > SIZE_MAX - offset) return -EOVERFLOW;
    size_t span = offset + size;
    uint32_t start = loc / device->blocksize;
    size_t blocks = span / device->blocksize;
    if (span % device->blocksize) blocks++;
    if (blocks > UINT32_MAX || blocks > SIZE_MAX / device->blocksize) return -EOVERFLOW;
    size_t bytes = blocks * device->blocksize;

    if (offset == 0 && bytes == size) {
        uint32_t count = write ? vfs_write_blocks(data, device, blocks, start) : vfs_read_blocks(data, device, blocks, start);
        return count == bytes ? (int)size : -EFAULT;
    }

    unsigned char* buf = kmalloc(bytes);
    if (buf == NULL) return -ENOMEM;
    if (vfs_read_blocks(buf, device, blocks, start) != bytes) {
        kfree(buf);
        return -EFAULT;
    }
    if (write) memcpy(buf + offset, data, size);
    else memcpy(data, buf + offset, size);

    uint32_t count = bytes;
    if (write) count = vfs_write_blocks(buf, device, blocks, start);
    kfree(buf);
    return count == bytes ? (int)size : -EFAULT;
}

int obj_write(int index, void* data, size_t size, uint32_t loc) {
    if (!obj_index_valid(index)) return -EINVAL;
    if (data == NULL && size != 0) return -EINVAL;
    if (size > INT32_MAX) return -EOVERFLOW;

    struct kernel_object* object = k_objects[index];
    if (object->flags & OBJECT_FLAG_IMAPPED) {
        if (currentps == NULL) return -ESRCH;
        int ret = interface_send(object->imap, currentps->pid, 0, data, size);
        return ret < 0 ? ret : (int)size;
    }
    if (object->flags & OBJECT_FLAG_BMAPPED) return obj_block_io(object, data, size, loc, 1);
    if (object->callback != NULL) {
        object->callback(index, BLOCK_WRITE, data, size, loc);
        return (int)size;
    }
    return -ENOSYS;
}

int obj_read(int index, void* data, size_t size, uint32_t loc) {
    if (!obj_index_valid(index)) return -EINVAL;
    if (data == NULL && size != 0) return -EINVAL;
    if (size > INT32_MAX) return -EOVERFLOW;

    struct kernel_object* object = k_objects[index];
    if (object->flags & OBJECT_FLAG_IMAPPED) {
        if (currentps == NULL) return -ESRCH;
        size_t sizeread = 0;
        int sender = interface_recv(object->imap, currentps->pid, data, size, &sizeread);
        return sender < 0 ? sender : (int)sizeread;
    }
    if (object->flags & OBJECT_FLAG_BMAPPED) return obj_block_io(object, data, size, loc, 0);
    if (object->callback != NULL) {
        object->callback(index, BLOCK_READ, data, size, loc);
        return (int)size;
    }
    return -ENOSYS;
}
