#ifndef _KERNEL_OBJ_H
#define _KERNEL_OBJ_H

#include <stdint.h>
#include <kernel/vfs.h>

#define OBJECT_FLAG_IMAPPED 0b01
#define OBJECT_FLAG_BMAPPED 0b10

typedef void (*obj_callback)(int, int, void*, size_t, uint32_t);

struct kernel_object {
    int creator;
    int flags;
    char* name;

    // if imapped is set, this object is mapped to this interface
    char* imap;
    // if bmapped is set, this object is mapped to this block device index
    uint32_t bmap;

    // this only gets called on read/write if the object isn't mapped anywhere else
    obj_callback callback;
};

extern struct kernel_object** k_objects;
extern size_t k_objects_count;

// creates a new object struct in k_objects with these values
// mapping flags are ignored and always set to 0 in the created object by this function
int obj_create(int creator, int flags, char* name, obj_callback callback);

// maps an object to an interface
int obj_imap(int index, char* intfname);

// maps an object to a block device
int obj_bmap(int index, char* bdname);

// deletes the object at said index
int obj_delete(int index);

// returns index of the first object to have this name
int obj_find(char* name);

// writes to an object
int obj_write(int index, void* data, size_t size, uint32_t loc);

// reads from an object
int obj_read(int index, void* data, size_t size, uint32_t loc);

extern struct vfs_mount_point* objfsmp;

int objfs_create(char* name);
int objfs_rebuild(struct vfs_mount_point* mp);

#endif
