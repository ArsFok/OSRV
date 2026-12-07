#include "io.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#define IO_DEBUG 1

ssize_t read_full(int fd, void *buffer, size_t count) {
    size_t total = 0;
    int finished = 0;
    int failed = 0;
    char *ptr = buffer;

    if (IO_DEBUG) {
        fprintf(stderr, "[IO][READ] Начало чтения: %zu байт\n", count);
    }

    while (total < count && !finished) {
        ssize_t bytes = read(fd, ptr + total, count - total);

        if (bytes > 0) {
            total += (size_t)bytes;
            if (IO_DEBUG) {
                fprintf(stderr, "[IO][READ] Получено: %zd, всего: %zu/%zu байт\n",
                        bytes, total, count);
            }
        } else if (bytes == 0) {
            finished = 1;
            if (IO_DEBUG) {
                fprintf(stderr, "[IO][READ] Соединение закрыто\n");
            }
        } else if (errno != EINTR) {
            failed = 1;
            finished = 1;
            if (IO_DEBUG) {
                perror("[IO][READ] Ошибка");
            }
        }
    }

    ssize_t result = failed ? -1 : (ssize_t)total;
    return result;
}

ssize_t write_full(int fd, const void *buffer, size_t count) {
    size_t total = 0;
    int finished = 0;
    int failed = 0;
    const char *ptr = buffer;

    if (IO_DEBUG) {
        fprintf(stderr, "[IO][WRITE] Начало отправки: %zu байт\n", count);
    }

    while (total < count && !finished) {
        ssize_t bytes = write(fd, ptr + total, count - total);

        if (bytes > 0) {
            total += (size_t)bytes;
            if (IO_DEBUG) {
                fprintf(stderr, "[IO][WRITE] Отправлено: %zd, всего: %zu/%zu байт\n",
                        bytes, total, count);
            }
        } else if (bytes == 0) {
            finished = 1;
            if (IO_DEBUG) {
                fprintf(stderr, "[IO][WRITE] Нет прогресса при отправке\n");
            }
        } else if (errno != EINTR) {
            failed = 1;
            finished = 1;
            if (IO_DEBUG) {
                perror("[IO][WRITE] Ошибка");
            }
        }
    }

    ssize_t result = failed ? -1 : (ssize_t)total;
    return result;
}
