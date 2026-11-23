
#include "queue.h"

int queue_init(struct priority_queue *queue) {
    if (queue == NULL) {
        return -1;
    }

    queue->size = 0;
    queue->stopped = 0;

    int status = pthread_mutex_init(&queue->mutex, NULL);

    if (status != 0) {
        return status;
    }

    status = pthread_cond_init(&queue->cond, NULL);

    if (status != 0) {
        pthread_mutex_destroy(&queue->mutex);
        return status;
    }

    return QUEUE_OK;
}

int queue_push(struct priority_queue *queue, struct queue_item item) {
    if (queue == NULL) {
        return -1;
    }

    int status = pthread_mutex_lock(&queue->mutex);

    if (status != 0) {
        return status;
    }

    // Проверяем остановку и переполнение
    if (queue->stopped || queue->size >= MAX_QUEUE_SIZE) {
        pthread_mutex_unlock(&queue->mutex);
        return -1;
    }

    // Вставляем запрос с учётом приоритета
    int i = queue->size;

    while (i > 0 &&
           queue->items[i - 1].req.priority < item.req.priority) {
        queue->items[i] = queue->items[i - 1];
        i--;
    }

    queue->items[i] = item;
    queue->size++;

    status = pthread_cond_signal(&queue->cond);

    int unlock_status = pthread_mutex_unlock(&queue->mutex);

    if (status != 0) {
        return status;
    }

    return unlock_status;
}

int queue_pop(struct priority_queue *queue, struct queue_item *item) {
    if (queue == NULL || item == NULL) {
        return -1;
    }

    int status = pthread_mutex_lock(&queue->mutex);

    if (status != 0) {
        return status;
    }

    // Ждём появления запроса или остановки очереди
    while (queue->size == 0 && !queue->stopped) {
        status = pthread_cond_wait(&queue->cond, &queue->mutex);

        if (status != 0) {
            pthread_mutex_unlock(&queue->mutex);
            return status;
        }
    }

    // Очередь остановлена и запросов больше нет
    if (queue->size == 0 && queue->stopped) {
        pthread_mutex_unlock(&queue->mutex);
        return QUEUE_STOPPED;
    }

    // Извлекаем первый элемент
    *item = queue->items[0];

    // Сдвигаем оставшиеся элементы
    for (int i = 0; i < queue->size - 1; i++) {
        queue->items[i] = queue->items[i + 1];
    }

    queue->size--;

    return pthread_mutex_unlock(&queue->mutex);
}

int queue_shutdown(struct priority_queue *queue) {
    if (queue == NULL) {
        return -1;
    }

    int status = pthread_mutex_lock(&queue->mutex);

    if (status != 0) {
        return status;
    }

    // Запрещаем добавление новых запросов
    queue->stopped = 1;

    // Будим все ожидающие рабочие потоки
    status = pthread_cond_broadcast(&queue->cond);

    int unlock_status = pthread_mutex_unlock(&queue->mutex);

    if (status != 0) {
        return status;
    }

    return unlock_status;
}

int queue_destroy(struct priority_queue *queue) {
    if (queue == NULL) {
        return -1;
    }

    int status = pthread_cond_destroy(&queue->cond);

    if (status != 0) {
        return status;
    }

    return pthread_mutex_destroy(&queue->mutex);
}
