CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra

all: xtide_sertest

xtide_sertest: xtide_sertest.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f xtide_sertest
