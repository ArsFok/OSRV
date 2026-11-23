#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <pthread.h>
#include <sys/un.h>
#include <signal.h>
#include <errno.h>

#include "queue.h"
#include "protocol.h"
#include "io.h"

#define SOCKET_PATH "/tmp/otp_server.sock"

volatile sig_atomic_t stop_server = 0;

void handle_sigint(int signal) {
    (void)signal;
    stop_server = 1;
}

struct response process_request(struct request req){
    struct response resp = {0};

    switch (req.command)
    {
    case CMD_ENCRYPT:
        resp.result = req.value ^ 42;
        resp.status = 0;
        break;
    case CMD_STATUS:
        resp.result = 1;
        resp.status = 0;
        break;
    case CMD_TIMER:
        resp.status = -1;
        break;
    default:
        resp.status = -1;
        break;
    }
    return resp;
}

void *worker_thread(void *arg) {

    struct priority_queue *queue = arg;

    while (1) {
        struct queue_item item;

        // Получаем запрос из очереди
        int status = queue_pop(queue, &item);

        if (status == QUEUE_STOPPED) {
            printf("[WORKER] Получен сигнал остановки\n");
            break;
        }

        if (status != QUEUE_OK) {
            fprintf(stderr, "[WORKER] Ошибка извлечения: %d\n", status);
            return NULL;
        }

        printf("[WORKER] Получен запрос с приоритетом: %d\n",
               item.req.priority);

        // Обрабатываем запрос
        struct response resp = process_request(item.req);

        // Отправляем ответ клиенту
        ssize_t bytes = write_full(item.client_fd, &resp, sizeof(resp));

        if (bytes != sizeof(resp)) {
            fprintf(stderr, "[WORKER] Ошибка отправки ответа\n");
        } else {
            printf("[WORKER] Ответ отправлен. Результат: %d\n",
                   resp.result);
        }

        // Закрываем соединение
        close(item.client_fd);
    }

    return NULL;
}


int main(){
    struct sigaction sa = {0};

    sa.sa_handler = handle_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction");
        return EXIT_FAILURE;
    }
    // создаем серверный сокет:
    int server_fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if(server_fd == -1){
        perror("socket");
        return EXIT_FAILURE;
    }
    // Указываем адрес сокета

    struct sockaddr_un address = {0};

    address.sun_family = AF_UNIX;

    snprintf(address.sun_path, sizeof(address.sun_path), "%s", SOCKET_PATH);

    // Удаляем файл сокета от предыдущего запроса
    unlink(SOCKET_PATH);

    // Привязываем сокет к адресу
    if(bind(server_fd, (struct sockaddr *)&address, sizeof(address)) == -1){
        perror("bind");
        close(server_fd);
        return EXIT_FAILURE;
    }
    if(listen(server_fd, 5) == -1){
        perror("listen");
        close(server_fd);
        unlink(SOCKET_PATH);
        return EXIT_FAILURE;
    }

    // Инициализируем приоритетную очередь
    struct priority_queue request_queue;

    if (queue_init(&request_queue) != 0) {
        fprintf(stderr, "Ошибка инициализации очереди\n");
        close(server_fd);
        unlink(SOCKET_PATH);
        return EXIT_FAILURE;
    }

    // Создаём рабочий поток
    pthread_t worker;

    if (pthread_create(&worker, NULL, worker_thread, &request_queue) != 0) {
        fprintf(stderr, "Ошибка создания рабочего потока\n");
        queue_destroy(&request_queue);
        close(server_fd);
        unlink(SOCKET_PATH);
        return EXIT_FAILURE;
    }

    // Принимаем подключение
    while (!stop_server) {
    int client_fd = accept(server_fd, NULL, NULL);

    if (client_fd == -1) {
        if (errno == EINTR && stop_server) {
            break;
        }

        perror("accept");
        break;
    }

        printf("[SERVER] Клиент подключился\n");

        // Получаем запрос 

        struct request req =  {0};

        ssize_t bytes = read_full(client_fd, &req, sizeof(req));
        
        if(bytes != sizeof(req)){
            fprintf(stderr, "Ошибка чтения запроса\n");
            close(client_fd);
            continue;
        }

        // Вводим информацию
        printf("[SERVER] Получено число:\n");
        printf("Приоритет: %d\n", req.priority);
        printf("Команда: %d\n", req.command);
        printf("Значение: %d\n", req.value);

        // Создаём элемент очереди
        struct queue_item item = {
            .req = req,
            .client_fd = client_fd
        };

        // Добавляем запрос в очередь
        if (queue_push(&request_queue, item) != 0) {
            fprintf(stderr, "Ошибка добавления запроса в очередь\n");
            close(client_fd);
            continue;
        }

        printf("[SERVER] Запрос добавлен в очередь\n"); 
    }
    printf("\n[SERVER] Начинаем завершение...\n");

    // Останавливаем очередь
    queue_shutdown(&request_queue);

    // Ждём завершения рабочего потока
    pthread_join(worker, NULL);

    // Уничтожаем очередь
    queue_destroy(&request_queue);

    // Закрываем серверный сокет
    close(server_fd);
    unlink(SOCKET_PATH);

    printf("[SERVER] Сервер остановлен\n");

    return EXIT_SUCCESS;
}