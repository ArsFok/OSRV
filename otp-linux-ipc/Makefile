CC = gcc
CFLAGS = -Wall -Wextra -Wpedantic -std=c11 -g
LDFLAGS = -pthread

COMMON = io.c queue.c

all: server client

server: server.c $(COMMON) queue.h protocol.h io.h
	$(CC) $(CFLAGS) server.c $(COMMON) $(LDFLAGS) -o server

client: client.c io.c protocol.h io.h
	$(CC) $(CFLAGS) client.c io.c $(LDFLAGS) -o client

clean:
	rm -f server client *.o

.PHONY: all clean
