# Sakarya Universitesi Bilgisayar Muhendisligi - Isletim Sistemleri (Grup 15)
# Coklu Is Parcacikli Uretici-Tuketici ve Kilitlenme Tespit Sistemi Makefile

CC      = gcc
CFLAGS  = -Wall -Wextra -pthread -O2 -Isrc
LDFLAGS = -pthread

TARGET  = app
SRCS    = src/main.c \
          src/producer.c \
          src/consumer.c \
          src/deadlock.c \
          src/common/utils.c
OBJS    = $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $(TARGET) $(OBJS) $(LDFLAGS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
