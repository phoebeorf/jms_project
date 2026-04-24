CC      = gcc
CFLAGS  = -Wall -Wextra -g -Wno-format-truncation

all: jms_coord jms_pool jms_console

jms_coord: jms_coord.c common.h
	$(CC) $(CFLAGS) -o jms_coord jms_coord.c

jms_pool: jms_pool.c common.h
	$(CC) $(CFLAGS) -o jms_pool jms_pool.c

jms_console: jms_console.c common.h
	$(CC) $(CFLAGS) -o jms_console jms_console.c

clean:
	rm -f jms_coord jms_pool jms_console

.PHONY: all clean
