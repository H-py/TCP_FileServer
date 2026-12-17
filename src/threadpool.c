#include "threadpool.h"
#include <errno.h>
#include <sys/eventfd.h>
#include <unistd.h>

// 工作线程只在操作队列时持锁。停止时先处理完排队任务，再退出。
static void *worker(void *arg) {
    Pool *p = arg;
    for (;;) {
        pthread_mutex_lock(&p->lock);
        // 等待时自动释放锁；醒来后任务可能已被其他线程取走，要重新判断。
        while (!p->head && !p->stopping) {
            pthread_cond_wait(&p->ready, &p->lock);
        }
        if (!p->head) {
            pthread_mutex_unlock(&p->lock);
            return NULL;
        }
        Job *job = p->head;
        p->head = job->next;
        if (!p->head) {
            p->tail = NULL;
        }
        pthread_mutex_unlock(&p->lock);

        job->run(job->arg);  // 文件操作期间不占用队列锁。

        pthread_mutex_lock(&p->lock);
        job->next = p->done;
        p->done = job;
        pthread_mutex_unlock(&p->lock);
        // 先发布结果再通知。此时 Reactor 可能已收走任务，不能再访问 job。
        while (eventfd_write(p->notify, 1) < 0 && errno == EINTR) {}
    }
}

// 初始化同步对象、通知描述符和固定数量的工作线程；失败回收已建资源并返回 -1。
int pool_start(Pool *p, unsigned count) {
    if (!count || count > 128) {
        return -1;
    }

    *p = (Pool){0};
    //初始化互斥锁、条件变量
    if (pthread_mutex_init(&p->lock, NULL)) {
        return -1;
    } 
    if (pthread_cond_init(&p->ready, NULL)) {
        pthread_mutex_destroy(&p->lock);
        return -1;
    }
    p->notify = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (p->notify < 0) { 
        pool_stop(p); 
        return -1; 
    }
    while (p->count < count) {
        if (pthread_create(&p->threads[p->count], NULL, worker, p)) {
            pool_stop(p);
            return -1;
        }
        p->count++;
    }
    return 0;
}

// 将任务追加到待执行队列，唤醒一个等待中的线程。
void pool_submit(Pool *p, Job *job) {
    pthread_mutex_lock(&p->lock);
    job->next = NULL;
    if (p->tail) {
        p->tail->next = job;
    } else {
        p->head = job;
    }
    p->tail = job;
    pthread_cond_signal(&p->ready);
    pthread_mutex_unlock(&p->lock);
}

// Reactor 清除通知计数并取走完成链表。通知可合并，也可能对应空链表。
Job *pool_collect(Pool *p) {
    /* 计数仅用于唤醒，实际完成数量由受锁保护的链表决定。 */
    eventfd_t count;
    while (eventfd_read(p->notify, &count) < 0 && errno == EINTR) {}
    pthread_mutex_lock(&p->lock);
    Job *list = p->done;
    p->done = NULL;
    pthread_mutex_unlock(&p->lock);
    return list;
}

// 唤醒全部线程并逐个等待退出，确保返回后不再有线程访问任务或连接。
void pool_stop(Pool *p) {
    pthread_mutex_lock(&p->lock);
    p->stopping = true;
    pthread_cond_broadcast(&p->ready);
    pthread_mutex_unlock(&p->lock);
    for (unsigned i = 0; i < p->count; i++) {
        pthread_join(p->threads[i], NULL);
    }
    if (p->notify >= 0) {
        close(p->notify);
    }
    pthread_cond_destroy(&p->ready);
    pthread_mutex_destroy(&p->lock);
}
