/* AINT - (A)IN (I)s (N)ow (T)hreaded
 * by jdp1024
 * Distributed under GPLv3
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "thread.h"
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>

struct AinWorker {
    HANDLE thread, work, done;
    volatile LONG stop;
    AinWorkFn fn;
    void *arg;
};

unsigned ain_thread_cpu_count(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
}

static unsigned __stdcall worker_main(void *arg)
{
    AinWorker *worker = (AinWorker *)arg;
    for (;;) {
        if (WaitForSingleObject(worker->work, INFINITE) != WAIT_OBJECT_0)
            return 1;
        if (InterlockedCompareExchange(&worker->stop, 0, 0))
            return 0;
        worker->fn(worker->arg);
        if (!SetEvent(worker->done))
            return 1;
    }
}

AinWorker *ain_worker_create(AinWorkFn work, void *arg)
{
    AinWorker *worker = (AinWorker *)calloc(1, sizeof *worker);
    if (!worker)
        return NULL;
    worker->fn = work;
    worker->arg = arg;
    worker->work = CreateEvent(NULL, FALSE, FALSE, NULL);
    worker->done = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (worker->work && worker->done)
        worker->thread = (HANDLE)_beginthreadex(NULL, 0, worker_main, worker, 0, NULL);
    if (!worker->thread) {
        ain_worker_free(worker);
        return NULL;
    }
    return worker;
}

int ain_worker_submit(AinWorker *worker)
{
    return ResetEvent(worker->done) && SetEvent(worker->work) ? 0 : -1;
}

int ain_worker_wait(AinWorker *worker, int wait)
{
    HANDLE handles[2] = {worker->done, worker->thread};
    DWORD result = WaitForMultipleObjects(2, handles, FALSE, wait ? INFINITE : 0);
    if (result == WAIT_TIMEOUT)
        return 0;
    return result == WAIT_OBJECT_0 ? 1 : -1;
}

void ain_worker_free(AinWorker *worker)
{
    if (!worker)
        return;
    if (worker->thread) {
        InterlockedExchange(&worker->stop, 1);
        if (!SetEvent(worker->work) ||
            WaitForSingleObject(worker->thread, INFINITE) != WAIT_OBJECT_0) {
            fprintf(stderr, "aint: failed to stop/join worker\n");
            abort();
        }
        CloseHandle(worker->thread);
    }
    if (worker->work) CloseHandle(worker->work);
    if (worker->done) CloseHandle(worker->done);
    free(worker);
}

#else
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <time.h>

struct AinWorker {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    int pending, done, stop, exited;
    AinWorkFn fn;
    void *arg;
};

unsigned ain_thread_cpu_count(void)
{
    long count = sysconf(_SC_NPROCESSORS_ONLN);
    if (count <= 0)
        return 0;
    return (unsigned long)count > UINT_MAX ? UINT_MAX : (unsigned)count;
}

/* A synchronization failure cannot safely release storage still in use. */
static void thread_check(int rc)
{
    if (rc) {
        fprintf(stderr, "aint: pthread synchronization failed: %s\n", strerror(rc));
        abort();
    }
}

static void worker_exited(void *arg)
{
    AinWorker *worker = (AinWorker *)arg;
    thread_check(pthread_mutex_lock(&worker->mutex));
    worker->exited = 1;
    thread_check(pthread_cond_signal(&worker->changed));
    thread_check(pthread_mutex_unlock(&worker->mutex));
}

static void *worker_main(void *arg)
{
    AinWorker *worker = (AinWorker *)arg;
    /* Also publish unexpected pthread_exit() from a callback. */
    pthread_cleanup_push(worker_exited, worker);
    thread_check(pthread_mutex_lock(&worker->mutex));
    for (;;) {
        while (!worker->pending && !worker->stop)
            thread_check(pthread_cond_wait(&worker->changed, &worker->mutex));
        if (worker->stop)
            break;
        worker->pending = 0;
        thread_check(pthread_mutex_unlock(&worker->mutex));
        worker->fn(worker->arg);
        thread_check(pthread_mutex_lock(&worker->mutex));
        worker->done = 1;
        thread_check(pthread_cond_signal(&worker->changed));
    }
    thread_check(pthread_mutex_unlock(&worker->mutex));
    pthread_cleanup_pop(1);
    return NULL;
}

AinWorker *ain_worker_create(AinWorkFn work, void *arg)
{
    AinWorker *worker = (AinWorker *)calloc(1, sizeof *worker);
    if (!worker)
        return NULL;
    worker->fn = work;
    worker->arg = arg;
    if (pthread_mutex_init(&worker->mutex, NULL)) {
        free(worker);
        return NULL;
    }
    if (pthread_cond_init(&worker->changed, NULL)) {
        thread_check(pthread_mutex_destroy(&worker->mutex));
        free(worker);
        return NULL;
    }
    if (pthread_create(&worker->thread, NULL, worker_main, worker)) {
        thread_check(pthread_cond_destroy(&worker->changed));
        thread_check(pthread_mutex_destroy(&worker->mutex));
        free(worker);
        return NULL;
    }
    return worker;
}

int ain_worker_submit(AinWorker *worker)
{
    int rc = 0;
    thread_check(pthread_mutex_lock(&worker->mutex));
    if (worker->exited)
        rc = -1;
    else {
        worker->done = 0;
        worker->pending = 1;
        thread_check(pthread_cond_signal(&worker->changed));
    }
    thread_check(pthread_mutex_unlock(&worker->mutex));
    return rc;
}

int ain_worker_wait(AinWorker *worker, int wait)
{
    int result;
    thread_check(pthread_mutex_lock(&worker->mutex));
    while (wait && !worker->done && !worker->exited)
        thread_check(pthread_cond_wait(&worker->changed, &worker->mutex));
    result = worker->done ? 1 : worker->exited ? -1 : 0;
    thread_check(pthread_mutex_unlock(&worker->mutex));
    return result;
}

void ain_worker_free(AinWorker *worker)
{
    if (!worker)
        return;
    thread_check(pthread_mutex_lock(&worker->mutex));
    worker->stop = 1;
    thread_check(pthread_cond_signal(&worker->changed));
    thread_check(pthread_mutex_unlock(&worker->mutex));
    thread_check(pthread_join(worker->thread, NULL));
    thread_check(pthread_cond_destroy(&worker->changed));
    thread_check(pthread_mutex_destroy(&worker->mutex));
    free(worker);
}
#endif

struct AinWorkQueue {
#ifdef _WIN32
    CRITICAL_SECTION mutex;
    CONDITION_VARIABLE work, changed;
#else
    pthread_mutex_t mutex;
    pthread_cond_t work, changed;
#endif
    AinTask *head, *tail;
    int stop;
};

static void queue_lock(AinWorkQueue *queue)
{
#ifdef _WIN32
    EnterCriticalSection(&queue->mutex);
#else
    thread_check(pthread_mutex_lock(&queue->mutex));
#endif
}

static void queue_unlock(AinWorkQueue *queue)
{
#ifdef _WIN32
    LeaveCriticalSection(&queue->mutex);
#else
    thread_check(pthread_mutex_unlock(&queue->mutex));
#endif
}

AinWorkQueue *ain_queue_create(void)
{
    AinWorkQueue *queue = (AinWorkQueue *)calloc(1, sizeof *queue);
    if (!queue)
        return NULL;
#ifdef _WIN32
    if (!InitializeCriticalSectionAndSpinCount(&queue->mutex, 0)) {
        free(queue);
        return NULL;
    }
    InitializeConditionVariable(&queue->work);
    InitializeConditionVariable(&queue->changed);
#else
    if (pthread_mutex_init(&queue->mutex, NULL)) {
        free(queue);
        return NULL;
    }
    if (pthread_cond_init(&queue->work, NULL)) {
        thread_check(pthread_mutex_destroy(&queue->mutex));
        free(queue);
        return NULL;
    }
    if (pthread_cond_init(&queue->changed, NULL)) {
        thread_check(pthread_cond_destroy(&queue->work));
        thread_check(pthread_mutex_destroy(&queue->mutex));
        free(queue);
        return NULL;
    }
#endif
    return queue;
}

int ain_queue_submit(AinWorkQueue *queue, AinTask *task)
{
    int rc = 0;
    queue_lock(queue);
    if (queue->stop)
        rc = -1;
    else {
        task->next = NULL;
        task->done = 0;
        if (queue->tail)
            queue->tail->next = task;
        else
            queue->head = task;
        queue->tail = task;
#ifdef _WIN32
        WakeConditionVariable(&queue->work);
#else
        thread_check(pthread_cond_signal(&queue->work));
#endif
    }
    queue_unlock(queue);
    return rc;
}

AinTask *ain_queue_take(AinWorkQueue *queue)
{
    AinTask *task;
    queue_lock(queue);
    while (!queue->stop && !queue->head) {
#ifdef _WIN32
        if (!SleepConditionVariableCS(&queue->work, &queue->mutex, INFINITE)) {
            fprintf(stderr, "aint: work queue wait failed: %lu\n", GetLastError());
            abort();
        }
#else
        thread_check(pthread_cond_wait(&queue->work, &queue->mutex));
#endif
    }
    task = queue->stop ? NULL : queue->head;
    if (task) {
        queue->head = task->next;
        if (!queue->head)
            queue->tail = NULL;
    }
    queue_unlock(queue);
    return task;
}

void ain_queue_complete(AinWorkQueue *queue, AinTask *task)
{
    queue_lock(queue);
    task->done = 1;
#ifdef _WIN32
    WakeConditionVariable(&queue->changed);
#else
    thread_check(pthread_cond_signal(&queue->changed));
#endif
    queue_unlock(queue);
}

int ain_queue_wait(AinWorkQueue *queue, AinTask *task, int wait)
{
    int done;
    queue_lock(queue);
    while (wait && !task->done) {
#ifdef _WIN32
        if (!SleepConditionVariableCS(&queue->changed, &queue->mutex, 100)) {
            DWORD error = GetLastError();
            if (error == ERROR_TIMEOUT)
                break;
            fprintf(stderr, "aint: completion wait failed: %lu\n", error);
            abort();
        }
#else
        struct timespec deadline;
        int rc;
        if (clock_gettime(CLOCK_REALTIME, &deadline)) {
            fprintf(stderr, "aint: cannot read clock for completion wait\n");
            abort();
        }
        deadline.tv_nsec += 100000000;
        if (deadline.tv_nsec >= 1000000000) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000;
        }
        rc = pthread_cond_timedwait(&queue->changed, &queue->mutex, &deadline);
        if (rc == ETIMEDOUT)
            break;
        thread_check(rc);
#endif
    }
    done = task->done;
    queue_unlock(queue);
    return done;
}

void ain_queue_stop(AinWorkQueue *queue)
{
    if (!queue)
        return;
    queue_lock(queue);
    queue->stop = 1;
#ifdef _WIN32
    WakeAllConditionVariable(&queue->work);
#else
    thread_check(pthread_cond_broadcast(&queue->work));
#endif
    queue_unlock(queue);
}

void ain_queue_free(AinWorkQueue *queue)
{
    if (!queue)
        return;
#ifdef _WIN32
    DeleteCriticalSection(&queue->mutex);
#else
    thread_check(pthread_cond_destroy(&queue->changed));
    thread_check(pthread_cond_destroy(&queue->work));
    thread_check(pthread_mutex_destroy(&queue->mutex));
#endif
    free(queue);
}
