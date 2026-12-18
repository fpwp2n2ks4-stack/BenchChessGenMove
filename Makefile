CC = clang
CFLAGS = -O3 -march=native -funroll-loops -std=c11 -Wall -Wextra -I.
LDFLAGS = -flto

UNAME_M := $(shell uname -m)

ifeq ($(UNAME_M),arm64)
QBB_SRC = board_qbb.c
else
QBB_SRC =
endif

SRCS = main.c common.c search.c \
       board_8x8.c board_0x88.c board_10x12.c board_15x15.c \
       board_plist.c board_pset.c board_magic.c board_kinder.c board_rotated.c board_rotpure.c board_oline.c board_16x16.c \
       board_kogge.c board_dumb7.c board_rotidx.c board_classical.c board_hyper.c \
       $(QBB_SRC)
OBJS = $(SRCS:.c=.o)

boards: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS)

$(OBJS): eng.h

clean:
	rm -f boards $(OBJS)

.PHONY: clean
