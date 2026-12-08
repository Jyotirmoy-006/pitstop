# source ~/qnx800/qnxsdp-env.sh && make
# SPDX-License-Identifier: MIT
CC     := qcc -Vgcc_ntox86_64
CFLAGS := -O2 -Wall -Wextra
all: server client
server: server.c
	$(CC) $(CFLAGS) -o $@ $<
client: client.c
	$(CC) $(CFLAGS) -o $@ $<
clean:
	rm -f server client
