CC = cc
CFLAGS = -Wall -Wextra -pedantic -std=c11 -O2
LDFLAGS = -pthread

SRC = src/common.c

all: server client

server: src/server.c $(SRC) src/common.h
	$(CC) $(CFLAGS) src/server.c $(SRC) -o server $(LDFLAGS)

client: src/client.c $(SRC) src/common.h
	$(CC) $(CFLAGS) src/client.c $(SRC) -o client $(LDFLAGS)

clean:
	rm -f server client

.PHONY: all clean
