#ifndef NTPODS_QUEUE_COMPAT_H
#define NTPODS_QUEUE_COMPAT_H
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
/* Only used from the BTstack main thread. PCM reader queues separately. */
typedef struct { uint8_t data[256]; unsigned head, count, capacity, item_size; } queue_t;
static inline void queue_init(queue_t *q, unsigned item_size, unsigned count) { assert(item_size * count <= sizeof(q->data)); memset(q, 0, sizeof(*q)); q->item_size=item_size; q->capacity=count; }
static inline bool queue_try_add(queue_t *q, const void *value) { if(q->count==q->capacity)return false; memcpy(q->data+((q->head+q->count)%q->capacity)*q->item_size,value,q->item_size); q->count++;return true; }
static inline bool queue_try_remove(queue_t *q, void *value) { if(!q->count)return false; memcpy(value,q->data+q->head*q->item_size,q->item_size);q->head=(q->head+1)%q->capacity;q->count--;return true; }
static inline unsigned queue_get_level(queue_t *q) {return q->count;}
#endif
