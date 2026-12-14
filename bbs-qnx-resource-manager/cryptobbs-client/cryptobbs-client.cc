
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include <devctl.h>

#include "include/bbs.h"

static volatile sig_atomic_t stop_requested = 0;

static void signal_handler(int signal_number) {
    if (signal_number == SIGINT) {
        stop_requested = 1;
    }
}

static void print_buffer(
    const std::vector<std::uint32_t> &buffer,
    size_t count,
    size_t next
) {
    size_t start = count == buffer.size() ? next : 0;

    printf("\n[CLIENT] Saved elements: %lu\n",
           static_cast<unsigned long>(count));

    for (size_t i = 0; i < count; i++) {
        size_t index = (start + i) % buffer.size();

        printf("%lu: %lu\n",
               static_cast<unsigned long>(i + 1),
               static_cast<unsigned long>(buffer[index]));
    }
}

int main() {
    int result = EXIT_FAILURE;

    struct sigaction action;
    memset(&action, 0, sizeof(action));

    action.sa_handler = signal_handler;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGINT, &action, NULL) != 0) {
        perror("sigaction");
        return result;
    }

    int fd = open("/dev/cryptobbs", O_RDWR);

    if (fd < 0) {
        perror("[CLIENT] open");
        return result;
    }

    bbs::BBSParams params = {866, 3, 263};

    int error = devctl(
        fd,
        SET_GEN_PARAMS,
        &params,
        sizeof(params),
        NULL
    );

    if (error == EOK) {
        std::vector<std::uint32_t> buffer(1024, 0);

        size_t count = 0;
        size_t next = 0;

        puts("[CLIENT] Parameters installed");
        puts("[CLIENT] Generating numbers...");
        puts("[CLIENT] Press Ctrl+C to stop");

        result = EXIT_SUCCESS;

        while (!stop_requested && result == EXIT_SUCCESS) {
            std::uint32_t element = 0;

            error = devctl(
                fd,
                GET_ELEMENT,
                &element,
                sizeof(element),
                NULL
            );

            if (error == EOK) {
                buffer[next] = element;
                next = (next + 1) % buffer.size();

                if (count < buffer.size()) {
                    count++;
                }
            } else if (error != EINTR || !stop_requested) {
                fprintf(stderr,
                        "[CLIENT] GET_ELEMENT: %s\n",
                        strerror(error));

                result = EXIT_FAILURE;
            }
        }

        print_buffer(buffer, count, next);
    } else {
        fprintf(stderr,
                "[CLIENT] SET_GEN_PARAMS: %s\n",
                strerror(error));
    }

    if (close(fd) != 0) {
        perror("[CLIENT] close");
        result = EXIT_FAILURE;
    }

    puts("[CLIENT] Connection closed");

    return result;
}
