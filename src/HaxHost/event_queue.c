/* event_queue.c —— 环形事件队列实现（见 event_queue.h）。 */
#include "event_queue.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static void queue_lock(hax_queue *q)
{
#ifdef _WIN32
    while (InterlockedExchange(&q->lock, 1) != 0) Sleep(0);
#else
    (void)q;
#endif
}

static void queue_unlock(hax_queue *q)
{
#ifdef _WIN32
    InterlockedExchange(&q->lock, 0);
#else
    (void)q;
#endif
}

void hax_queue_init(hax_queue *q)
{
    if (!q) return;
    memset(q, 0, sizeof *q);
}

void hax_queue_destroy(hax_queue *q)
{
    if (!q) return;
    hax_queue_clear(q);
}

void hax_queue_push(hax_queue *q, const hax_event *ev)
{
    if (!q || !ev) return;
    queue_lock(q);
    if (q->count == HAX_QUEUE_CAPACITY) {
        /* 满：丢最旧的一条，腾位置给新事件（文本增量丢一点无妨，状态/结束事件更重要） */
        hax_event old = q->items[q->head];
        free(old.text);
        free(old.text2);
        q->head = (q->head + 1) % HAX_QUEUE_CAPACITY;
        q->count--;
        q->dropped++;
    }
    int tail = (q->head + q->count) % HAX_QUEUE_CAPACITY;
    q->items[tail] = *ev;
    q->count++;
    queue_unlock(q);
}

int hax_queue_pop(hax_queue *q, hax_event *out)
{
    if (!q || !out) return 0;
    queue_lock(q);
    if (q->count == 0) {
        queue_unlock(q);
        return 0;
    }
    *out = q->items[q->head];
    q->head = (q->head + 1) % HAX_QUEUE_CAPACITY;
    q->count--;
    queue_unlock(q);
    return 1;
}

void hax_queue_clear(hax_queue *q)
{
    if (!q) return;
    queue_lock(q);
    for (int i = 0; i < q->count; i++) {
        hax_event *ev = &q->items[(q->head + i) % HAX_QUEUE_CAPACITY];
        free(ev->text);
        free(ev->text2);
        ev->text = NULL;
        ev->text2 = NULL;
    }
    q->head = 0;
    q->count = 0;
    queue_unlock(q);
}

int hax_queue_count(hax_queue *q)
{
    if (!q) return 0;
    queue_lock(q);
    int n = q->count;
    queue_unlock(q);
    return n;
}
