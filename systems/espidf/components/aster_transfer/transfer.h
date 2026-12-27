/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct {
    /* Read at most size bytes; negative on timeout/error. */
    int (*read)(void *context,uint8_t *data,size_t size);
    /* Return 0 after accepting the complete line, or a negative I/O error. */
    int (*reply)(void *context, const char *line);
    void *context;
    /* 0 receive, 1 verify, 2 received (not installed), 3 failure. */
    void (*progress)(void *context,unsigned phase,uint32_t done,uint32_t total,int error);
} aster_transfer_io_t;
/* Caller validates/maps the destination and serializes access. */
int aster_transfer_receive(const char *path,uint32_t length,uint32_t crc,uint32_t offset,const aster_transfer_io_t *io);
uint32_t aster_transfer_crc32(uint32_t crc,const uint8_t *data,size_t size);
int aster_transfer_package_path(const char *remote,char *out,size_t capacity);
int aster_transfer_staged_path(const char *remote, char *out, size_t capacity);
/* Only discard the exact upload verified by length and transfer CRC. */
int aster_transfer_discard(const char *path, uint32_t length, uint32_t crc);
int aster_idf_transfer_register(void);
