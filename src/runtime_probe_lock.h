#ifndef RUNTIME_PROBE_LOCK_H
#define RUNTIME_PROBE_LOCK_H
#include <stddef.h>
#include <stdint.h>
/* sotc: the light probe map is read with the game's lock held (runtime_probe_lock.c). Called once,
 * after the CPU patches, while image and room are writable. room: loader memory within +-2 GiB of
 * the image that ends up executable. */
void runtime_probe_lock_install(unsigned char *image, uint64_t size, unsigned char *room, size_t room_size);
#endif
