#ifndef INFINOS_VIRTIO_BLK_H
#define INFINOS_VIRTIO_BLK_H

#include <stdint.h>

extern uintptr_t storage_mmio_vaddr;

extern uintptr_t virtio_blk_queue_vaddr;
extern uintptr_t virtio_blk_queue_paddr;

void virtio_blk_probe(void);
uint64_t virtio_blk_capacity(void);
int virtio_blk_ready(void);
int virtio_blk_read_sector(uint64_t sector, uint8_t *output);
int virtio_blk_read_sectors(
    uint64_t first_sector,
    uint32_t sector_count,
    uint8_t *output);
int virtio_blk_write_sectors(
    uint64_t first_sector,
    uint32_t sector_count,
    const uint8_t *input);
int virtio_blk_write_sector(uint64_t sector, const uint8_t *input);

#endif
