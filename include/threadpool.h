#ifndef _THREADPOOL_H
#define _THREADPOOL_H


#pragma once
#include <pthread.h>
#include <stdbool.h>

// 任务由调用方持有，提交后必须等到完成队列交还任务才能复用或释放。
typedef struct Job {
    struct Job *next; // 链表指针，提交时置空，完成后交给 Reactor。
    void (*run)(void *); // 任务函数，参数由调用方指定。
    void *arg; // 任务参数，调用方可传递任意指针。
} Job;

typedef struct {
    pthread_t threads[128]; // 最大线程数
    unsigned count; // 当前线程数
    pthread_mutex_t lock; // 保护任务队列和完成队列
    pthread_cond_t ready; // 等待新任务或停止信号
    Job *head, *tail;  // 等待执行的任务，队尾加入、队头取出。
    Job *done;         // 已完成的任务，Reactor 一次取走整条链表。
    int notify;        // 注册到 epoll 的 eventfd，只用于唤醒 Reactor。
    bool stopping; // 停止标志，停止前禁止新的提交。
} Pool;

// 生命周期：启动 -> 提交和收取任务 -> 停止。停止前须禁止新的提交。
int pool_start(Pool *p, unsigned count);
void pool_submit(Pool *p, Job *job);
Job *pool_collect(Pool *p);
void pool_stop(Pool *p);


#endif