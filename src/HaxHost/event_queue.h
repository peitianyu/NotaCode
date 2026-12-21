/* event_queue.h —— 工作线程 → UI 线程的事件队列（固定容量环形缓冲 + 自旋锁）。
 * 只依赖 C99 + 两个 Win32 原语（InterlockedExchange/Sleep），tcc 的测试也能编。 */
#ifndef HAX_EDIT_EVENT_QUEUE_H
#define HAX_EDIT_EVENT_QUEUE_H

#include "hax_api.h"

#define HAX_QUEUE_CAPACITY 2048

struct hax_queue {
    hax_event items[HAX_QUEUE_CAPACITY];
    int head; /* 下一个要取的位置 */
    int count;
    volatile long lock;
    int dropped; /* 因队列满而丢弃的事件数（调试/诊断用） */
};

void hax_queue_init(hax_queue *q);
void hax_queue_destroy(hax_queue *q);
/* 入队（按值复制，事件里的字符串指针随之转移给队列）。队列满时丢弃最旧的一条。 */
void hax_queue_push(hax_queue *q, const hax_event *ev);
/* 取一条：1 = 成功（字符串所有权移到 *out），0 = 空。 */
int hax_queue_pop(hax_queue *q, hax_event *out);
/* 清空队列并释放其中事件持有的字符串。 */
void hax_queue_clear(hax_queue *q);
/* 当前排队条数。 */
int hax_queue_count(hax_queue *q);

#endif /* HAX_EDIT_EVENT_QUEUE_H */
