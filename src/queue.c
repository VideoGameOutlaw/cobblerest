/* Message queues with blocking send and receive. Waiters are served in
 * priority order (FIFO among equal priorities); a waiting receiver gets a
 * message copied straight into its buffer. */
#include "kernel.h"

#include <string.h>

void cr_queue_init(cr_queue *q, const char *name, void *buf, size_t item_size, uint32_t cap)
{
    memset(q, 0, sizeof *q);
    cr__list_init(&q->senders);
    cr__list_init(&q->receivers);
    q->name = name;
    q->buf = buf;
    q->item_size = item_size;
    q->cap = buf ? cap : 0;
    cr__enter();
    q->id = cr__k.next_obj_id++;
    q->next_all = cr__k.all_queues;
    cr__k.all_queues = q;
    cr__exit();
}

static void put(cr_queue *q, const void *item)
{
    uint32_t slot = (q->head + q->count) % q->cap;
    memcpy(q->buf + (size_t)slot * q->item_size, item, q->item_size);
    q->count++;
}

static void get(cr_queue *q, void *item)
{
    memcpy(item, q->buf + (size_t)q->head * q->item_size, q->item_size);
    q->head = (q->head + 1) % q->cap;
    q->count--;
}

/* Safe from simulated interrupts with timeout CR_NO_WAIT. */
int cr_queue_send(cr_queue *q, const void *item, cr_tick timeout)
{
    if (!cr__may_block(timeout))
        return CR_EPERM;
    cr__enter();
    if (!cr__list_empty(&q->receivers)) {
        cr_task *r = CR_LINK_TASK(q->receivers.head.next);
        memcpy(r->xfer, item, q->item_size);
        cr__wake(r, CR_OK);
        cr__resched();
        cr__exit();
        return CR_OK;
    }
    if (q->count < q->cap) {
        put(q, item);
        cr__exit();
        return CR_OK;
    }
    if (timeout == CR_NO_WAIT) {
        cr__exit();
        return CR_EFULL;
    }
    cr_task *cur = cr__k.current;
    cur->xfer = (void *)(uintptr_t)item;
    cr__block_current(&q->senders, timeout, CR_OBJ_QUEUE_SEND, q->id);
    cr__exit();
    return cur->wait_result;
}

int cr_queue_recv(cr_queue *q, void *item, cr_tick timeout)
{
    if (!cr__may_block(timeout))
        return CR_EPERM;
    cr__enter();
    if (q->count > 0) {
        get(q, item);
        if (!cr__list_empty(&q->senders)) {
            cr_task *s = CR_LINK_TASK(q->senders.head.next);
            put(q, s->xfer);
            cr__wake(s, CR_OK);
            cr__resched();
        }
        cr__exit();
        return CR_OK;
    }
    if (!cr__list_empty(&q->senders)) { /* zero-capacity rendezvous */
        cr_task *s = CR_LINK_TASK(q->senders.head.next);
        memcpy(item, s->xfer, q->item_size);
        cr__wake(s, CR_OK);
        cr__resched();
        cr__exit();
        return CR_OK;
    }
    if (timeout == CR_NO_WAIT) {
        cr__exit();
        return CR_WOULDBLOCK;
    }
    cr_task *cur = cr__k.current;
    cur->xfer = item;
    cr__block_current(&q->receivers, timeout, CR_OBJ_QUEUE_RECV, q->id);
    cr__exit();
    return cur->wait_result;
}
