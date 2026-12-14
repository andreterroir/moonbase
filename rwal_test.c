#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "assertf.h"
#include "rwal.h"
#include "rwal_internal.h"
#include "unity/unity.h"

// required by unity
void setUp() {}
void tearDown() {}

void _parse_initialized_header()
{
	char buf[BSIZE];
	struct Header h;
	uint64_t device_blocks = 1 << 30;
	initialize_header(buf, device_blocks);

	TEST_ASSERT_EQUAL(0, parse_header(buf, &h));

	TEST_ASSERT_EQUAL_STRING_LEN("RWL", h.magic, MAGIC_SIZE);
	TEST_ASSERT_EQUAL(1, h.version);
	TEST_ASSERT_EQUAL(0, h.iseq);
	TEST_ASSERT_NOT_EQUAL(0, h.irnd);
	TEST_ASSERT_EQUAL(device_blocks, h.blocks);
	TEST_ASSERT_EQUAL(4096, h.ioffset);
	TEST_ASSERT_EQUAL(4096, h.soffset);
	TEST_ASSERT_EQUAL(4096, h.eoffset);
	TEST_ASSERT_EQUAL_HEX(0xD594A75F, h.crc);
}

void _parse_header_invalid_magic()
{
	char buf[HEADER_SIZE];
	memcpy(buf, init_header, HEADER_SIZE);

	// mangle magic
	memcpy(buf, "HAL", 3);

	struct Header h;
	TEST_ASSERT_EQUAL(-1, parse_header(buf, &h));
}

void _initialize_header()
{
	char buffer[BSIZE];
	uint64_t device_blocks = 1 << 28; // 1TiB in 4096 (1<<12) device_blocks
	initialize_header(buffer, device_blocks);

	const char *bp = buffer;

    // 0:	3b magic "RWL"
	TEST_ASSERT_EQUAL_STRING_LEN("RWL", bp, MAGIC_SIZE);

	// 3:	1b version (currently 1)
	bp += MAGIC_SIZE;
	TEST_ASSERT_EQUAL_UINT(1, bp[0]);
	bp += VERSION_SIZE;

	// 4:	4b iseq - incarnation sequence number
	uint32_t iseq;
	bp = readu32le(bp, &iseq);
	TEST_ASSERT_EQUAL_UINT32(0, iseq);

	// 8:	4b irnd - random incarnation salt
	uint32_t irnd_size = 4;
	TEST_ASSERT_NOT_EQUAL_MEMORY(0, bp, irnd_size);
	bp += irnd_size;

	// 12:	8b blocks - size of the device in blocks
	uint64_t blocks;
	bp = readu64le(bp, &blocks);
	TEST_ASSERT_EQUAL_UINT64(device_blocks, blocks);

	// 20:	8b ioffset - starting incarnation offset
	uint64_t ioffset;
	bp = readu64le(bp, &ioffset);
	TEST_ASSERT_EQUAL_UINT64(4096, ioffset);

	// 28:	8b soffset - log start offset
	uint64_t soffset;
	bp = readu64le(bp, &soffset);
	TEST_ASSERT_EQUAL_UINT64(4096, soffset);

	// 36:	8b eoffset - log end offset
	uint64_t eoffset;
	bp = readu64le(bp, &eoffset);
	TEST_ASSERT_EQUAL_UINT64(4096, eoffset);

	// 44:	4b crc
	uint32_t crc;
	bp = readu32le(bp, &crc);
	TEST_ASSERT_EQUAL_HEX32(0x5E0EFE16, crc);

	// 48:	zero padding until end of the block
	TEST_ASSERT_EACH_EQUAL_MEMORY(0, bp, 1, BSIZE - HEADER_SIZE);
}

void _write_initialized_header()
{
	char buf[BSIZE];
	uint64_t device_blocks = 1UL << 36;
	initialize_header(buf, device_blocks);

	struct Header h;
	TEST_ASSERT_EQUAL(0, parse_header(buf, &h));

	uint8_t version = h.version;
	uint32_t iseq = h.iseq;
	uint32_t irnd = h.irnd;
	device_blocks = h.blocks;
	uint64_t ioffset = h.ioffset;
	uint64_t soffset = h.soffset;
	uint64_t eoffset = h.eoffset;
	uint32_t crc = h.crc;

	write_header(buf, h);
	parse_header(buf, &h);

	TEST_ASSERT_EQUAL(version, h.version);
	TEST_ASSERT_EQUAL(iseq, h.iseq);
	TEST_ASSERT_EQUAL(irnd, h.irnd);
	TEST_ASSERT_EQUAL_HEX64(device_blocks, h.blocks);
	TEST_ASSERT_EQUAL(ioffset, h.ioffset);
	TEST_ASSERT_EQUAL(soffset, h.soffset);
	TEST_ASSERT_EQUAL(eoffset, h.eoffset);
	TEST_ASSERT_EQUAL(crc, h.crc);
}

void _encode_rheader()
{
	const char payload[] = { 0xca, 0xfe, 0xba, 0xbe };
	const int plen = sizeof(payload);
	char buf[RHEADER_SIZE];
	const int iseq = 92;
	const int irnd = 0xfeed;

	encode_rheader(buf, iseq, irnd, payload, plen);

	const char *bp = buf;

	uint32_t val;
	bp = readu32le(bp, &val);
	TEST_ASSERT_EQUAL(iseq, val);

	bp = readu32le(bp, &val);
	TEST_ASSERT_EQUAL(irnd, val);

	bp = readu32le(bp, &val);
	TEST_ASSERT_EQUAL(plen, val);

	// header CRC
	bp = readu32le(bp, &val);
	TEST_ASSERT_EQUAL_HEX(0x7A606998u, val);

	// payload CRC
	bp = readu32le(bp, &val);
	TEST_ASSERT_EQUAL_HEX(0xD3B7F26Cu, val);
}

void _parse_rheader()
{
	char buf[RHEADER_SIZE];
	char payload[] = { 0xBE, 0xC0, 0xFF, 0xEE };
	int iseq = 5;
	int irnd = 997;
	int plen = sizeof(payload);
	encode_rheader(buf, iseq, irnd, payload, plen);

	struct RecordHeader header;
	parse_rheader(buf, &header);

	TEST_ASSERT_EQUAL(iseq, header.iseq);
	TEST_ASSERT_EQUAL(irnd, header.irnd);
	TEST_ASSERT_EQUAL(plen, header.plen);
	TEST_ASSERT_EQUAL_HEX(0x57D1B283, header.hcrc);
	TEST_ASSERT_EQUAL_HEX(0xB66E92FE, header.pcrc);
}

void _parse_rheader_invalid_crc()
{
	char buf[RHEADER_SIZE];
	char payload[] = { 0xAB, 0xCD, 0xEF };
	encode_rheader(buf, 3, 499, payload, sizeof(payload));

	// mangle header CRC
	writeu32le(buf + HCRC_OFFSET, 0x11223344);

	struct RecordHeader header;
	parse_rheader(buf, &header);
	// Parsing succeeds with invalid CRC, which must be verified separately.
	TEST_ASSERT_EQUAL(sizeof(payload), header.plen);
}

void _readu32le()
{
	char bytes[4] = { 0x0F, 0x00, 0x00, 0xF0 };
	uint32_t val;
	readu32le(bytes, &val);
	TEST_ASSERT_EQUAL_HEX32(0xF000000FUL, val);

	char placeholder[4] = { 0xAA, 0xAA, 0xAA, 0xAA };
	readu32le(placeholder, &val);
	TEST_ASSERT_EQUAL_HEX32(0xAAAAAAAAUL, val);
}

void _readu64le()
{
	char bytes[8] = { 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0 };
	uint64_t val;
	readu64le(bytes, &val);
	TEST_ASSERT_EQUAL_HEX64(0xF00000000000000FUL, val);

	char placeholder[8] = { 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA };
	readu64le(placeholder, &val);
	TEST_ASSERT_EQUAL_HEX64(0xAAAAAAAAAAAAAAAAUL, val);
}

void _crc32c()
{
	char beef[4] = { 0xde, 0xad, 0xbe, 0xef };
	TEST_ASSERT_EQUAL_HEX32(0xF1DC778E, crc32c(beef, 4));

	char zero[1] = { 0x00 };
	TEST_ASSERT_EQUAL_HEX32(0x527D5351, crc32c(zero, 1));

	char five32[4] = {0x05, 0x00, 0x00, 0x00};
	TEST_ASSERT_EQUAL_HEX32(0xEE00D08C, crc32c(five32, 4));
	char five8[1] = {0x05};
	TEST_ASSERT_EQUAL_HEX32(0x678C474D, crc32c(five8, 1));

	// make the CRC computation to go through each step to reach 8 byte
	// alignment boundary and to process the remaining tail data
	// 1 byte + 2 bytes + 4 bytes + 40 bytes + 4 bytes + 2 bytes + 1 byte
	const char bytes[54] = {
		0x60, 0xea, 0xe5, 0x09, 0xc6, 0x9b, 0xfd, 0x1d, 0x2d, 0x56, 0x99, 0xd6, 0xd0,
		0x69, 0x15, 0x93, 0x15, 0xc6, 0x6d, 0x52, 0xf9, 0x84, 0x6e, 0x24, 0x07, 0x93,
		0xc6, 0xfb, 0x42, 0x39, 0x01, 0xe6, 0x43, 0x3a, 0x0d, 0x8d, 0x73, 0x23, 0x77,
		0x39, 0xf5, 0x8e, 0x6f, 0xda, 0x40, 0x1f, 0xbb, 0x61, 0x06, 0xfd, 0x31, 0x72,
		0xe2, 0x0c
	};
	for (int i = 0; i < 8; i++) {
		char *misaligned = (char *) aligned_alloc(8, sizeof(bytes) + i);
		char *ptr = misaligned + i;
		memcpy(ptr, bytes, 54);
		TEST_ASSERT_EQUAL_HEX32(0x33BBC033, crc32c(ptr, 1));
		TEST_ASSERT_EQUAL_HEX32(0xF92FD2F6, crc32c(ptr, 2));
		TEST_ASSERT_EQUAL_HEX32(0x518A4818, crc32c(ptr, 3));
		TEST_ASSERT_EQUAL_HEX32(0xB0199D75, crc32c(ptr, 4));
		TEST_ASSERT_EQUAL_HEX32(0xF388CBF1, crc32c(ptr, 5));
		TEST_ASSERT_EQUAL_HEX32(0x58AA60C0, crc32c(ptr, 6));
		TEST_ASSERT_EQUAL_HEX32(0xDDEEFC53, crc32c(ptr, 7));
		TEST_ASSERT_EQUAL_HEX32(0xBFA31F36, crc32c(ptr, 8));
		TEST_ASSERT_EQUAL_HEX32(0xDB159C1A, crc32c(ptr, 9));
		TEST_ASSERT_EQUAL_HEX32(0x6707AC08, crc32c(ptr, 54));
	}
}

void _append_within_first_block()
{
	const int nblocks = 2;
	char path[] = "/tmp/rwal-test-XXXXXX";
	int fd = mkstemp(path);
	unlink(path);
	TEST_ASSERT_NOT_EQUAL(-1, fd);
	// the extended area - whole file here - is zero-filled
	TEST_ASSERT_EQUAL(0, ftruncate(fd, nblocks * BSIZE));

	struct Log log;
	memset(&log.header, 0, sizeof log.header);
	const uint32_t iseq = 0, irnd = 0x12345678;
	log.header.iseq = iseq;
	log.header.irnd = irnd;
	log.header.blocks = nblocks;
	// start of the first data block
	log.header.ioffset = BSIZE;
	log.header.soffset = BSIZE;
	log.header.eoffset = BSIZE;
	log.fd = fd;
	log.buf = aligned_alloc(4096, BSIZE);
	log.roffset = -1; // append mode
	TEST_ASSERT_NOT_NULL(log.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, log.buf, BSIZE, BSIZE));

	int plen = 69;
	int rcount = 5;
	int data_size = rcount * (RHEADER_SIZE + plen);
	ASSERTF(data_size < BSIZE, "test data %d bytes must fit in a block of %d",
			data_size, BSIZE);
	for (int i = 0; i < rcount; i++) {
		char payload[plen];
		memset(payload, 0xF0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	// do not persist log header, let reads discover the data

	// read the data via a new log instance
	struct Log fresh = log;
	fresh.buf = aligned_alloc(4096, BSIZE);
	TEST_ASSERT_NOT_NULL(fresh.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, fresh.buf, BSIZE, BSIZE));
	// start reads at the beginnning of the first data block
	fresh.roffset = BSIZE;

	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&fresh, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	free(log.buf);
	free(fresh.buf);
	close(fd);
}

void _append_split_header()
{
	// A failed read of a record header straddling the block boundary
	// must leave the single buffer holding the rolled-back block, so
	// the following append fills the rest of that block instead of
	// flushing a foreign block over it.
	const int nblocks = 4;
	char path[] = "/tmp/rwal-test-XXXXXX";
	int fd = mkstemp(path);
	unlink(path);
	TEST_ASSERT_NOT_EQUAL(-1, fd);
	TEST_ASSERT_EQUAL(0, ftruncate(fd, nblocks * BSIZE));

	char block[BSIZE];
	memset(block, 0, sizeof block);
	int pos = 0;
	const uint32_t iseq = 7, irnd = 0x12345678;
	int plen = 388;
	int rcount = 10;
	for (int i = 0; i < rcount; i++) {
		char payload[plen];
		memset(payload, 0xA0 + i, sizeof payload);
		encode_rheader(block + pos, iseq, irnd, payload, sizeof payload);
		memcpy(block + pos + RHEADER_SIZE, payload, sizeof payload);
		pos += RHEADER_SIZE + sizeof payload;
	}
	int existing_bytes = (RHEADER_SIZE + plen) * rcount;
	// the header of the next appended record is split across blocks
	ASSERTF(existing_bytes < BSIZE, "existing records %d bytes, block %d",
			existing_bytes, BSIZE);
	ASSERTF(existing_bytes + RHEADER_SIZE > BSIZE,
			"next header must straddle the block: existing %d + header %zu <= %d",
			existing_bytes, RHEADER_SIZE, BSIZE);
	TEST_ASSERT_EQUAL(existing_bytes, pos);
	TEST_ASSERT_EQUAL(BSIZE, pwrite(fd, block, sizeof block, BSIZE));

	struct Log log;
	memset(&log.header, 0, sizeof log.header);
	log.header.iseq = iseq;
	log.header.irnd = irnd;
	log.header.blocks = nblocks;
	log.header.ioffset = BSIZE;
	log.header.soffset = BSIZE;
	log.header.eoffset = BSIZE; // stale, everything is discovered
	log.fd = fd;
	log.buf = aligned_alloc(4096, BSIZE);
	TEST_ASSERT_NOT_NULL(log.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, log.buf, BSIZE, BSIZE));
	log.roffset = BSIZE;

	struct RecordHeader rheader;
	char payload[4096];
	int n = 0;
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	char new_record[] = { 0xde, 0xad, 0xbe, 0xef };
	lappend_record(&log, new_record, sizeof new_record);
	lfsync(log);

	char reread[BSIZE];
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, reread, BSIZE, BSIZE));
	// the already existing records are preserved after append
	TEST_ASSERT_EQUAL_MEMORY(block, reread, existing_bytes);

	struct Log fresh = log;
	fresh.buf = aligned_alloc(4096, BSIZE);
	TEST_ASSERT_NOT_NULL(fresh.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, fresh.buf, BSIZE, BSIZE));
	fresh.roffset = BSIZE;
	n = 0;
	while (lread_record(&fresh, &rheader, payload) != -1) {
		n++;
		if (n == rcount + 1) {
			TEST_ASSERT_EQUAL_MEMORY(payload, new_record, rheader.plen);
		}
	}
	// the newly appended record is readable
	TEST_ASSERT_EQUAL(rcount + 1, n);

	free(log.buf);
	free(fresh.buf);
	close(fd);
}

void _append_split_payload()
{
	const int nblocks = 4;
	char path[] = "/tmp/rwal-test-XXXXXX";
	int fd = mkstemp(path);
	unlink(path);
	TEST_ASSERT_NOT_EQUAL(-1, fd);
	TEST_ASSERT_EQUAL(0, ftruncate(fd, nblocks * BSIZE));

	struct Log log;
	memset(&log.header, 0, sizeof log.header);
	const uint32_t iseq = 0, irnd = 0x12345678;
	log.header.iseq = iseq;
	log.header.irnd = irnd;
	log.header.blocks = nblocks;
	// start of the first data block
	log.header.ioffset = BSIZE;
	log.header.soffset = BSIZE;
	log.header.eoffset = BSIZE;
	log.fd = fd;
	log.buf = aligned_alloc(4096, BSIZE);
	log.roffset = -1; // append mode
	TEST_ASSERT_NOT_NULL(log.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, log.buf, BSIZE, BSIZE));

	int plen = 512;
	int rcount = 8;
	int data_size = rcount * (RHEADER_SIZE + plen);
	// payload is split across blocks
	ASSERTF(data_size - plen < BSIZE, "data %d bytes minus last payload %d "
			"must fit in a block of %d", data_size, plen, BSIZE);
	ASSERTF(data_size > BSIZE, "data %d bytes must exceed a block of %d",
			data_size, BSIZE);
	for (int i = 0; i < rcount; i++) {
		char payload[plen];
		memset(payload, 0xE0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);

	struct Log fresh = log;
	fresh.buf = aligned_alloc(4096, BSIZE);
	TEST_ASSERT_NOT_NULL(fresh.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, fresh.buf, BSIZE, BSIZE));
	fresh.roffset = BSIZE;

	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&fresh, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);
	TEST_ASSERT_EQUAL(BSIZE + data_size, fresh.roffset);

	free(log.buf);
	free(fresh.buf);
	close(fd);
}

void _append_multiblock_payload()
{
	const int nblocks = 10; // 9 data blocks
	char path[] = "/tmp/rwal-test-XXXXXX";
	int fd = mkstemp(path);
	unlink(path);
	TEST_ASSERT_NOT_EQUAL(-1, fd);
	TEST_ASSERT_EQUAL(0, ftruncate(fd, nblocks * BSIZE));

	struct Log log;
	memset(&log.header, 0, sizeof log.header);
	const uint32_t iseq = 0, irnd = 0x12345678;
	log.header.iseq = iseq;
	log.header.irnd = irnd;
	log.header.blocks = nblocks;
	// start of the first data block
	log.header.ioffset = BSIZE;
	log.header.soffset = BSIZE;
	log.header.eoffset = BSIZE;
	log.fd = fd;
	log.buf = aligned_alloc(4096, BSIZE);
	log.roffset = -1; // append mode
	TEST_ASSERT_NOT_NULL(log.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, log.buf, BSIZE, BSIZE));

	int plen = 8800; // more than two blocks
	int rcount = 3;
	int data_size = rcount * (RHEADER_SIZE + plen);
	ASSERTF(data_size < BSIZE * nblocks, "test data %d bytes exceeds %d blocks",
			data_size, nblocks);
	for (int i = 0; i < rcount; i++) {
		char payload[plen];
		memset(payload, 0xC0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);

	struct Log fresh = log;
	fresh.buf = aligned_alloc(4096, BSIZE);
	TEST_ASSERT_NOT_NULL(fresh.buf);
	TEST_ASSERT_EQUAL(BSIZE, pread(fd, fresh.buf, BSIZE, BSIZE));
	fresh.roffset = BSIZE;

	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&fresh, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);
	TEST_ASSERT_EQUAL(BSIZE + data_size, fresh.roffset);

	free(log.buf);
	free(fresh.buf);
	close(fd);
}

int main()
{
	UNITY_BEGIN();
	RUN_TEST(_parse_initialized_header);
	RUN_TEST(_parse_header_invalid_magic);
	RUN_TEST(_initialize_header);
	RUN_TEST(_write_initialized_header);
	RUN_TEST(_encode_rheader);
	RUN_TEST(_parse_rheader);
	RUN_TEST(_parse_rheader_invalid_crc);
	RUN_TEST(_readu32le);
	RUN_TEST(_readu64le);
	RUN_TEST(_crc32c);
	RUN_TEST(_append_within_first_block);
	RUN_TEST(_append_split_header);
	RUN_TEST(_append_split_payload);
	RUN_TEST(_append_multiblock_payload);
	return UNITY_END();
}
