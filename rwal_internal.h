#ifndef rwal_internal_h
#define rwal_internal_h

#include <stdint.h>

#include "rwal.h"

void initialize_header(uint8_t *buf, uint64_t blocks);
int parse_header(const uint8_t *buf, struct Header *header);
void write_header(uint8_t *buf, struct Header header);
void encode_rheader(uint8_t *buf, uint32_t iseq, uint32_t irnd, const void *bytes, uint32_t count);
void parse_rheader(const uint8_t *buf, struct RecordHeader *header);

const uint8_t* readu32le(const uint8_t *buf, uint32_t *i);
const uint8_t* readu64le(const uint8_t *buf, uint64_t *i);
uint8_t* writeu32le(uint8_t *buf, uint32_t val);
uint8_t* writeu64le(uint8_t *buf, uint64_t val);

uint32_t crc32c(const void *buf, size_t count);

#endif
