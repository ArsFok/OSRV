#include "queue.h"

#include <stddef.h>

static void insert_by_priority(struct priority_queue *queue,
                               struct queue_item item) {
    int index = queue->size;

    while (index > 0 &&
           queue->items[index - 1].req.priority < item.req.priority) {
        queue->items[index] = queue->items[index - 1];
        index--;
    }

    queue->items[index] = item;
    queue->size++;
}

static void take_first_item(struct priority_queue *queue,
                            struct queue_item *item) {
    *item = queue->items[0];

    for (int i = 0; i + 1 < queue->size; i++) {
        queue->items[i] = queue->items[i + 1];
    }

    queue->size--;
}

int queue_init(struct priority_queue *queue) {
    int status = -1;

    if (queue != NULL) {
        queue->size = 0;
        queue->stopped = 0;
        status = pthread_mutex_init(&queue->mutex, NULL);

        if (status == 0) {
            status = pthread_cond_init(&queue->cond, NULL);
            if (status != 0) {
                pthread_mutex_destroy(&queue->mutex);
            }
        }
    }

    return status;
}

int queue_push(struct priority_queue *queue, struct queue_item item) {
    int status = -1;

    if (queue != NULL) {
        status = pthread_mutex_lock(&queue->mutex);

        if (status == 0) {
            if (queue->stopped || queue->size >= MAX_QUEUE_SIZE) {
                status = -1;
            } else {
                insert_by_priority(queue, item);
                status = pthread_cond_signal(&queue->cond);
            }

            int unlock_status = pthread_mutex_unlock(&queue->mutex);
            if (status == 0) {
                status = unlock_status;
            }
        }
    }

    return status;
}

int queue_pop(struct priority_queue *queue, struct queue_item *item) {
    int status = -1;

    if (queue != NULL && item != NULL) {
        status = pthread_mutex_lock(&queue->mutex);

        if (status == 0) {
            while (queue->size == 0 && !queue->stopped && status == 0) {
                status = pthread_cond_wait(&queue->cond, &queue->mutex);
            }

            if (status == 0 && queue->size == 0 && queue->stopped) {
                status = QUEUE_STOPPED;
            } else if (status == 0) {
                take_first_item(queue, item);
            }

            int unlock_status = pthread_mutex_unlock(&queue->mutex);
            if (status == 0) {
                status = unlock_status;
            }
        }
    }

    return status;
}

int queue_shutdown(struct priority_queue *queue) {
    int status = -1;

    if (queue != NULL) {
        status = pthread_mutex_lock(&queue->mutex);

        if (status == 0) {
            queue->stopped = 1;
            status = pthread_cond_broadcast(&queue->cond);
            int unlock_status = pthread_mutex_unlock(&queue->mutex);
            if (status == 0) {
                status = unlock_status;
            }
        }
    }

    return status;
}

int queue_destroy(struct priority_queue *queue) {
    int status = -1;

    if (queue != NULL) {
        status = pthread_cond_destroy(&queue->cond);
        if (status == 0) {
            status = pthread_mutex_destroy(&queue->mutex);
        }
    }

    return status;
}
