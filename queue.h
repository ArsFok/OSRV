
#ifndef QUEUE_H
#define QUEUE_H

#include "protocol.h"
#include <pthread.h>

#define MAX_QUEUE_SIZE 100

// Результаты работы очереди
#define QUEUE_OK 0
#define QUEUE_STOPPED 1

struct queue_item {
    struct request req;
    int client_fd;
    int event_fd;
};

struct priority_queue {
    struct queue_item items[MAX_QUEUE_SIZE];
    int size;
    int stopped;

    pthread_mutex_t mutex;
    pthread_cond_t cond;
};

int queue_init(struct priority_queue *queue);
int queue_push(struct priority_queue *queue, struct queue_item item);
int queue_pop(struct priority_queue *queue, struct queue_item *item);
int queue_shutdown(struct priority_queue *queue);
int queue_destroy(struct priority_queue *queue);

#endif
