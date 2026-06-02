CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11 -Iinclude -pthread
LDFLAGS = -lpthread

SRC     = src/crackle.c
OBJ     = $(SRC:.c=.o)

.PHONY: all test clean

all: libcrackle.a

libcrackle.a: $(OBJ)
	ar rcs $@ $^

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

test: test_crackle
	./test_crackle

test_crackle: tests/test_crackle.c libcrackle.a
	$(CC) $(CFLAGS) -o $@ tests/test_crackle.c -L. -lcrackle $(LDFLAGS)

clean:
	rm -f src/*.o libcrackle.a test_crackle
