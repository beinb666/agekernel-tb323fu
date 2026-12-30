#ifndef AGE_PERSIST_H
#define AGE_PERSIST_H

#include "age/types.h"

#define AGE_PERSIST_MAGIC 0x50454741U
#define AGE_PERSIST_VERSION 1U
#define AGE_PERSIST_SLOT_SIZE (32U * 1024U)
#define AGE_PERSIST_SLOT_COUNT 4U

struct age_persist_store {
    uint8_t *base;
    size_t size;
    uint8_t lock;
    uint64_t lock_timeouts;
    uint64_t corruption_events;
};

age_status_t age_persist_init(struct age_persist_store *store,
                                  void *base,
                                  size_t size);
age_status_t age_persist_read(struct age_persist_store *store,
                                  uint32_t record,
                                  void *buffer,
                                  size_t size);
age_status_t age_persist_write(struct age_persist_store *store,
                                   uint32_t record,
                                   const void *buffer,
                                   size_t size);

#endif
