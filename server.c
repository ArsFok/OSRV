#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "io.h"
#include "protocol.h"
#include "queue.h"

#define SOCKET_PATH "/tmp/otp_server.sock"
#define MAX_CLIENTS 128

struct event_registry {
    int fds[MAX_CLIENTS];
    size_t count;
    pthread_mutex_t mutex;
};

struct server_context {
    struct priority_queue queue;
    struct event_registry events;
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

static int init_context(struct server_context *ctx) {
    int result = pthread_mutex_init(&ctx->events.mutex, NULL);
    if (result == 0) {
        ctx->events.count = 0;
        if (queue_init(&ctx->queue) != QUEUE_OK) {
            fprintf(stderr, "[SERVER] Ошибка инициализации очереди\n");
            pthread_mutex_destroy(&ctx->events.mutex);
            result = -1;
        }
    } else {
        fprintf(stderr, "pthread_mutex_init: %s\n", strerror(result));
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

static void notify_clients(struct event_registry *events) {
    const uint64_t one = 1;
    pthread_mutex_lock(&events->mutex);
    for (size_t i = 0; i < events->count; i++) {
        ssize_t written;
        do {
            written = write(events->fds[i], &one, sizeof(one));
        } while (written < 0 && errno == EINTR);
        if (written < 0 && errno != EAGAIN) perror("[EVENTFD] write");
    }
    pthread_mutex_unlock(&events->mutex);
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
    if (write_full(item.client_fd, &resp, sizeof(resp)) != sizeof(resp)) {
        fprintf(stderr, "[WORKER] Ошибка отправки ответа\n");
    } else {
        printf("[WORKER] Ответ отправлен: %d\n", resp.result);
    }
    close(item.client_fd);
    notify_clients(&ctx->events);
    unregister_eventfd(&ctx->events, item.event_fd);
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
    queue_destroy(&ctx->queue);
    pthread_mutex_destroy(&ctx->events.mutex);
}

static int run_server(int server_fd, int signal_fd) {
    int result = EXIT_FAILURE;
    struct server_context ctx;
    if (init_context(&ctx) == 0) {
        pthread_t worker;
        int error = pthread_create(&worker, NULL, worker_thread, &ctx);
        if (error == 0) {
            accept_clients(server_fd, signal_fd, &ctx);
            puts("[SERVER] Завершение...");
            queue_shutdown(&ctx.queue);
            pthread_join(worker, NULL);
            puts("[SERVER] Остановлен");
            result = EXIT_SUCCESS;
        } else {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
        }
        destroy_context(&ctx);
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
