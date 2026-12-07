#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "io.h"
#include "protocol.h"
#include "queue.h"

#define SOCKET_PATH "/tmp/otp_server.sock"
#define MAX_CLIENTS 128
#define MAX_TIMERS 128
#define MAX_TIMER_SECONDS 3600

struct event_registry {
    int fds[MAX_CLIENTS];
    size_t count;
    pthread_mutex_t mutex;
};

struct timer_item {
    int event_fd;
    struct timespec deadline;
};

struct timer_scheduler {
    struct timer_item items[MAX_TIMERS];
    size_t count;
    int stopped;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
};

struct server_context {
    struct priority_queue queue;
    struct event_registry events;
    struct timer_scheduler timers;
};

static int create_signal_fd(void) {
    int fd = -1;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);

    int error = pthread_sigmask(SIG_BLOCK, &mask, NULL);
    if (error == 0) {
        fd = signalfd(-1, &mask, SFD_CLOEXEC);
        if (fd < 0) perror("signalfd");
    } else {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(error));
    }
    return fd;
}

static int ignore_sigpipe(void) {
    struct sigaction action = {0};
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    int status = sigaction(SIGPIPE, &action, NULL);
    if (status < 0) perror("sigaction(SIGPIPE)");
    return status;
}

static int create_server_socket(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) {
        struct sockaddr_un addr = {0};
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCKET_PATH);
        unlink(SOCKET_PATH);

        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
            listen(fd, 16) < 0) {
            perror("bind/listen");
            close(fd);
            unlink(SOCKET_PATH);
            fd = -1;
        }
    } else {
        perror("socket");
    }
    return fd;
}

static int init_timer_scheduler(struct timer_scheduler *timers) {
    int result = pthread_mutex_init(&timers->mutex, NULL);
    if (result == 0) {
        pthread_condattr_t attr;
        result = pthread_condattr_init(&attr);
        if (result == 0) {
            result = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
            if (result == 0) {
                result = pthread_cond_init(&timers->cond, &attr);
            }
            pthread_condattr_destroy(&attr);
        }
        if (result != 0) pthread_mutex_destroy(&timers->mutex);
    }
    if (result == 0) {
        timers->count = 0;
        timers->stopped = 0;
    }
    return result;
}

static int init_context(struct server_context *ctx) {
    int result = pthread_mutex_init(&ctx->events.mutex, NULL);
    if (result == 0) {
        ctx->events.count = 0;
        result = queue_init(&ctx->queue);
        if (result == 0) {
            result = init_timer_scheduler(&ctx->timers);
            if (result != 0) queue_destroy(&ctx->queue);
        }
        if (result != 0) pthread_mutex_destroy(&ctx->events.mutex);
    }
    return result;
}

static int recv_eventfd(int sock) {
    char byte = 0;
    struct iovec iov = {.iov_base = &byte, .iov_len = sizeof(byte)};
    union {
        struct cmsghdr align;
        char buffer[CMSG_SPACE(sizeof(int))];
    } control = {0};
    struct msghdr msg = {0};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buffer;
    msg.msg_controllen = sizeof(control);

    ssize_t received;
    do {
        received = recvmsg(sock, &msg, 0);
    } while (received < 0 && errno == EINTR);

    int fd = -1;
    if (received == 1) {
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        while (cmsg != NULL) {
            if (cmsg->cmsg_level == SOL_SOCKET &&
                cmsg->cmsg_type == SCM_RIGHTS &&
                cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
                memcpy(&fd, CMSG_DATA(cmsg), sizeof(fd));
            }
            cmsg = CMSG_NXTHDR(&msg, cmsg);
        }
    }

    if (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
        if (fd >= 0) close(fd);
        fd = -1;
    }
    return fd;
}

static int register_eventfd(struct event_registry *events, int fd) {
    int result = -1;
    pthread_mutex_lock(&events->mutex);
    if (events->count < MAX_CLIENTS) {
        events->fds[events->count] = fd;
        events->count++;
        printf("[EVENTFD] Зарегистрирован FD=%d, всего=%zu\n",
               fd, events->count);
        result = 0;
    }
    pthread_mutex_unlock(&events->mutex);
    return result;
}

static void unregister_eventfd(struct event_registry *events, int fd) {
    pthread_mutex_lock(&events->mutex);
    size_t index = 0;
    while (index < events->count && events->fds[index] != fd) {
        index++;
    }
    if (index < events->count) {
        for (size_t j = index; j + 1 < events->count; j++) {
            events->fds[j] = events->fds[j + 1];
        }
        events->count--;
        close(fd);
        printf("[EVENTFD] Удалён FD=%d, осталось=%zu\n",
               fd, events->count);
    }
    pthread_mutex_unlock(&events->mutex);
}

static void notify_client(struct event_registry *events, int fd) {
    const uint64_t one = 1;
    pthread_mutex_lock(&events->mutex);
    size_t index = 0;
    while (index < events->count && events->fds[index] != fd) {
        index++;
    }
    if (index < events->count) {
        ssize_t written;
        do {
            written = write(fd, &one, sizeof(one));
        } while (written < 0 && errno == EINTR);
        if (written != sizeof(one)) perror("[EVENTFD] write");
    }
    pthread_mutex_unlock(&events->mutex);
}

static int add_timer(struct timer_scheduler *timers, int fd, int seconds) {
    struct timespec now;
    int result = -1;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        pthread_mutex_lock(&timers->mutex);
        if (!timers->stopped && timers->count < MAX_TIMERS) {
            struct timer_item item = {.event_fd = fd, .deadline = now};
            item.deadline.tv_sec += seconds;
            timers->items[timers->count] = item;
            timers->count++;
            pthread_cond_signal(&timers->cond);
            result = 0;
        }
        pthread_mutex_unlock(&timers->mutex);
    }
    return result;
}

static size_t earliest_timer(const struct timer_scheduler *timers) {
    size_t best = 0;
    for (size_t i = 1; i < timers->count; i++) {
        const struct timespec a = timers->items[i].deadline;
        const struct timespec b = timers->items[best].deadline;
        if (a.tv_sec < b.tv_sec ||
            (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec)) {
            best = i;
        }
    }
    return best;
}

static struct timer_item remove_timer(struct timer_scheduler *timers,
                                      size_t index) {
    struct timer_item item = timers->items[index];
    timers->count--;
    timers->items[index] = timers->items[timers->count];
    return item;
}

static void *timer_thread(void *arg) {
    struct server_context *ctx = arg;
    struct timer_scheduler *timers = &ctx->timers;
    int running = 1;
    pthread_mutex_lock(&timers->mutex);
    while (running) {
        if (timers->stopped) {
            running = 0;
        } else if (timers->count == 0) {
            pthread_cond_wait(&timers->cond, &timers->mutex);
        } else {
            size_t index = earliest_timer(timers);
            struct timespec deadline = timers->items[index].deadline;
            int status = pthread_cond_timedwait(&timers->cond,
                                                 &timers->mutex, &deadline);
            if (status == ETIMEDOUT && !timers->stopped) {
                struct timer_item item = remove_timer(timers, index);
                pthread_mutex_unlock(&timers->mutex);
                notify_client(&ctx->events, item.event_fd);
                unregister_eventfd(&ctx->events, item.event_fd);
                printf("[TIMER] Уведомление отправлено\n");
                pthread_mutex_lock(&timers->mutex);
            } else if (status != 0 && status != ETIMEDOUT) {
                fprintf(stderr, "[TIMER] pthread_cond_timedwait: %s\n",
                        strerror(status));
                timers->stopped = 1;
            }
        }
    }
    pthread_mutex_unlock(&timers->mutex);
    return NULL;
}

static void shutdown_timers(struct timer_scheduler *timers) {
    pthread_mutex_lock(&timers->mutex);
    timers->stopped = 1;
    pthread_cond_broadcast(&timers->cond);
    pthread_mutex_unlock(&timers->mutex);
}

static void close_eventfds(struct event_registry *events) {
    pthread_mutex_lock(&events->mutex);
    for (size_t i = 0; i < events->count; i++) {
        close(events->fds[i]);
    }
    events->count = 0;
    pthread_mutex_unlock(&events->mutex);
}

static struct response process_request(struct request req) {
    struct response resp = {.status = -1, .result = 0};
    switch (req.command) {
        case CMD_ENCRYPT:
            resp.result = req.value ^ 42;
            resp.status = 0;
            break;
        case CMD_STATUS:
            resp.result = 1;
            resp.status = 0;
            break;
        case CMD_TIMER:
        default:
            break;
    }
    return resp;
}

static void process_queue_item(struct server_context *ctx,
                               struct queue_item item) {
    struct response resp = process_request(item.req);
    int is_timer = item.req.command == CMD_TIMER;
    int scheduled = 0;

    if (is_timer) {
        if (item.req.value >= 0 && item.req.value <= MAX_TIMER_SECONDS &&
            add_timer(&ctx->timers, item.event_fd, item.req.value) == 0) {
            resp.status = 0;
            resp.result = item.req.value;
            scheduled = 1;
            printf("[TIMER] Таймер запланирован на %d сек.\n", item.req.value);
        } else {
            fprintf(stderr, "[TIMER] Неверное время или таймеров слишком много\n");
        }
    }

    if (write_full(item.client_fd, &resp, sizeof(resp)) != sizeof(resp)) {
        fprintf(stderr, "[WORKER] Ошибка отправки ответа\n");
    } else {
        printf("[WORKER] Ответ отправлен: %d\n", resp.result);
    }
    close(item.client_fd);
    if (!is_timer) notify_client(&ctx->events, item.event_fd);
    if (!scheduled) unregister_eventfd(&ctx->events, item.event_fd);
}

static void *worker_thread(void *arg) {
    struct server_context *ctx = arg;
    int running = 1;
    while (running) {
        struct queue_item item;
        int status = queue_pop(&ctx->queue, &item);
        if (status == QUEUE_STOPPED) {
            running = 0;
        } else if (status == QUEUE_OK) {
            process_queue_item(ctx, item);
        } else {
            fprintf(stderr, "[WORKER] queue_pop: %d\n", status);
        }
    }
    return NULL;
}

static int read_and_enqueue(int client_fd, int event_fd,
                            struct server_context *ctx) {
    int result = -1;
    struct request req = {0};
    if (read_full(client_fd, &req, sizeof(req)) != sizeof(req)) {
        fprintf(stderr, "[SERVER] Ошибка чтения запроса\n");
    } else if (req.priority < 0 || req.priority > 10) {
        fprintf(stderr, "[SERVER] Некорректный приоритет\n");
    } else {
        struct queue_item item = {
            .req = req, .client_fd = client_fd, .event_fd = event_fd
        };
        if (queue_push(&ctx->queue, item) == QUEUE_OK) {
            printf("[SERVER] Запрос в очереди (priority=%d)\n", req.priority);
            result = 0;
        } else {
            fprintf(stderr, "[SERVER] Не удалось добавить запрос\n");
        }
    }
    return result;
}

static void handle_client(int client_fd, struct server_context *ctx) {
    int event_fd = recv_eventfd(client_fd);
    if (event_fd < 0) {
        fprintf(stderr, "[SERVER] Клиент не передал eventfd\n");
        close(client_fd);
    } else if (register_eventfd(&ctx->events, event_fd) != 0) {
        fprintf(stderr, "[SERVER] Реестр eventfd заполнен\n");
        close(event_fd);
        close(client_fd);
    } else if (read_and_enqueue(client_fd, event_fd, ctx) != 0) {
        unregister_eventfd(&ctx->events, event_fd);
        close(client_fd);
    }
}

static int accept_client(int server_fd, struct server_context *ctx) {
    int result = 0;
    int client_fd = accept(server_fd, NULL, NULL);
    if (client_fd >= 0) {
        handle_client(client_fd, ctx);
    } else if (errno != EINTR) {
        perror("accept");
        result = -1;
    }
    return result;
}

static int process_signal(int signal_fd) {
    struct signalfd_siginfo info;
    ssize_t received = read(signal_fd, &info, sizeof(info));
    if (received == sizeof(info)) {
        puts("[SERVER] Получен сигнал завершения");
    } else {
        fprintf(stderr, "[SERVER] Ошибка чтения signalfd\n");
    }
    return 0;
}

static int process_poll_events(struct pollfd fds[2],
                               struct server_context *ctx) {
    int running = 1;
    if (fds[1].revents & POLLIN) {
        running = process_signal(fds[1].fd);
    } else if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        fprintf(stderr, "[SERVER] Ошибка signalfd\n");
        running = 0;
    } else if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        fprintf(stderr, "[SERVER] Ошибка серверного сокета\n");
        running = 0;
    } else if (fds[0].revents & POLLIN) {
        running = accept_client(fds[0].fd, ctx) == 0;
    }
    return running;
}

static void accept_clients(int server_fd, int signal_fd,
                           struct server_context *ctx) {
    struct pollfd fds[2] = {
        {.fd = server_fd, .events = POLLIN},
        {.fd = signal_fd, .events = POLLIN}
    };
    int running = 1;
    puts("[SERVER] Ожидание клиентов...");
    while (running) {
        int result = poll(fds, 2, -1);
        if (result < 0) {
            if (errno != EINTR) {
                perror("poll");
                running = 0;
            }
        } else {
            running = process_poll_events(fds, ctx);
        }
    }
}

static void destroy_context(struct server_context *ctx) {
    close_eventfds(&ctx->events);
    pthread_cond_destroy(&ctx->timers.cond);
    pthread_mutex_destroy(&ctx->timers.mutex);
    queue_destroy(&ctx->queue);
    pthread_mutex_destroy(&ctx->events.mutex);
}

static int run_workers(int server_fd, int signal_fd,
                       struct server_context *ctx) {
    int result = EXIT_FAILURE;
    pthread_t timer_worker;
    int error = pthread_create(&timer_worker, NULL, timer_thread, ctx);
    if (error == 0) {
        pthread_t request_worker;
        error = pthread_create(&request_worker, NULL, worker_thread, ctx);
        if (error == 0) {
            accept_clients(server_fd, signal_fd, ctx);
            puts("[SERVER] Завершение...");
            queue_shutdown(&ctx->queue);
            pthread_join(request_worker, NULL);
            result = EXIT_SUCCESS;
        } else {
            fprintf(stderr, "pthread_create(worker): %s\n", strerror(error));
        }
        shutdown_timers(&ctx->timers);
        pthread_join(timer_worker, NULL);
    } else {
        fprintf(stderr, "pthread_create(timer): %s\n", strerror(error));
    }
    return result;
}

static int run_server(int server_fd, int signal_fd) {
    int result = EXIT_FAILURE;
    struct server_context ctx;
    if (init_context(&ctx) == 0) {
        result = run_workers(server_fd, signal_fd, &ctx);
        destroy_context(&ctx);
        puts("[SERVER] Остановлен");
    }
    return result;
}

int main(void) {
    int result = EXIT_FAILURE;
    int signal_fd = create_signal_fd();
    if (signal_fd >= 0) {
        if (ignore_sigpipe() == 0) {
            int server_fd = create_server_socket();
            if (server_fd >= 0) {
                result = run_server(server_fd, signal_fd);
                close(server_fd);
                unlink(SOCKET_PATH);
            }
        }
        close(signal_fd);
    }
    return result;
}
