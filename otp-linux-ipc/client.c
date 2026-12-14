#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "protocol.h"
#include "io.h"

#define SOCKET_PATH "/tmp/otp_server.sock"
#define MAX_TIMER_SECONDS 3600

static int send_eventfd(int sock, int event_fd) {
    char byte = 'E';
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

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &event_fd, sizeof(event_fd));

    ssize_t sent;
    do {
        sent = sendmsg(sock, &msg, 0);
    } while (sent < 0 && errno == EINTR);

    return sent == 1 ? 0 : -1;
}

static int connect_server(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) {
        struct sockaddr_un address = {0};
        address.sun_family = AF_UNIX;
        snprintf(address.sun_path, sizeof(address.sun_path), "%s", SOCKET_PATH);

        if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
            perror("connect");
            close(fd);
            fd = -1;
        }
    } else {
        perror("socket");
    }
    return fd;
}

static int read_integer(const char *prompt, int *value) {
    int result = 0;
    printf("%s", prompt);
    fflush(stdout);
    if (scanf("%d", value) != 1) {
        fprintf(stderr, "[CLIENT] Некорректное число\n");
        result = -1;
    }
    return result;
}

static int read_request(struct request *req) {
    int result = read_integer("Введите приоритет (0-10): ", &req->priority);
    if (result == 0 && (req->priority < 0 || req->priority > 10)) {
        fprintf(stderr, "[CLIENT] Некорректный приоритет\n");
        result = -1;
    }
    if (result == 0) {
        result = read_integer("Введите команду (1 - ENCRYPT, 2 - TIMER, 3 - STATUS): ",
                              &req->command);
    }
    if (result == 0) {
        result = read_integer("Введите значение: ", &req->value);
    }
    if (result == 0 && req->command == CMD_TIMER &&
        (req->value < 0 || req->value > MAX_TIMER_SECONDS)) {
        fprintf(stderr, "[CLIENT] Для таймера нужно от 0 до 3600 секунд\n");
        result = -1;
    }
    return result;
}

static int exchange_request(int sock, int *timeout_ms) {
    int result = -1;
    struct request req = {0};
    struct response resp = {0};
    if (read_request(&req) == 0) {
        if (write_full(sock, &req, sizeof(req)) != sizeof(req)) {
            fprintf(stderr, "[CLIENT] Не удалось отправить запрос\n");
        } else if (read_full(sock, &resp, sizeof(resp)) != sizeof(resp)) {
            fprintf(stderr, "[CLIENT] Не удалось получить ответ\n");
        } else {
            printf("[CLIENT] Статус: %d\n[CLIENT] Результат: %d\n",
                   resp.status, resp.result);
            if (resp.status == 0) {
                *timeout_ms = req.command == CMD_TIMER ?
                              req.value * 1000 + 5000 : 5000;
                result = 0;
            } else {
                fprintf(stderr, "[CLIENT] Сервер отклонил запрос\n");
            }
        }
    }
    return result;
}

static int poll_eventfd(int event_fd, int timeout_ms) {
    struct pollfd pfd = {.fd = event_fd, .events = POLLIN};
    int result;
    do {
        result = poll(&pfd, 1, timeout_ms);
    } while (result < 0 && errno == EINTR);

    if (result == 0) {
        fprintf(stderr, "[CLIENT] Тайм-аут ожидания eventfd\n");
        result = -1;
    } else if (result < 0) {
        perror("poll");
    } else if (!(pfd.revents & POLLIN)) {
        fprintf(stderr, "[CLIENT] eventfd не готов: revents=%d\n", pfd.revents);
        result = -1;
    } else {
        result = 0;
    }
    return result;
}

static int wait_notification(int event_fd, int timeout_ms) {
    int result = -1;
    if (poll_eventfd(event_fd, timeout_ms) == 0) {
        uint64_t count = 0;
        if (read(event_fd, &count, sizeof(count)) == sizeof(count)) {
            printf("[CLIENT] Асинхронное уведомление получено, счётчик: %llu\n",
                   (unsigned long long)count);
            result = 0;
        } else {
            perror("read(eventfd)");
        }
    }
    return result;
}

static int run_client(int client_fd, int event_fd) {
    int result = EXIT_FAILURE;
    int timeout_ms = 5000;
    if (send_eventfd(client_fd, event_fd) != 0) {
        perror("sendmsg(SCM_RIGHTS)");
    } else {
        puts("[CLIENT] eventfd передан серверу");
        if (exchange_request(client_fd, &timeout_ms) == 0 &&
            wait_notification(event_fd, timeout_ms) == 0) {
            result = EXIT_SUCCESS;
        }
    }
    return result;
}

int main(void) {
    int result = EXIT_FAILURE;
    int event_fd = eventfd(0, EFD_NONBLOCK);
    if (event_fd < 0) {
        perror("eventfd");
    } else {
        int client_fd = connect_server();
        if (client_fd >= 0) {
            result = run_client(client_fd, event_fd);
            close(client_fd);
        }
        close(event_fd);
    }
    return result;
}
