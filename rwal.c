#define _GNU_SOURCE // O_DIRECT - has to be defined before includes

#include <fcntl.h> // open
#include <linux/fs.h> // BLKPBSZGET
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h> // exit, aligned_alloc
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/stat.h> // statx
#include <unistd.h> // read

#include "assertf.h"
#include "crc32c.h"
#include "rwal.h"
#include "rwal_internal.h"

const uint8_t init_header[HEADER_SIZE] = {
	0x52, 0x57, 0x4C, // magic: "RWL"
	0x01, // version: 1
	0x00, 0x00, 0x00, 0x00, // iseq: 0
	0xAA, 0xAA, 0xAA, 0xAA, // irnd: placeholder
	0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, // blocks: placeholder
	0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // ioffset: 4096
	0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // soffset: 4096
	0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // eoffset: 4096
	0xAA, 0xAA, 0xAA, 0xAA, // crc: placeholder
};

/*
   Open an existing or initialize a new log. When blocks is 0, path must be an
   existing block device; when blocks >= 2, path is opened or created as a
   regular file (allocated to blocks BSIZE blocks when initializing a new log).
   Positions the log file offset at the beginning of the first
   data block.
 */
struct Log lopen(char *path, bool append, uint64_t blocks);
int recover(struct Log *log, uint64_t offset);
void write_header(uint8_t *buf, struct Header header);
void bread(int fd, uint8_t *buf);
void bwrite(int fd, uint8_t *buf);
void bseek(int fd, uint64_t offset);
void append(int fd, uint8_t *buf, uint64_t *offset, const uint8_t *bytes, size_t count);

#define ASSERT_OFFSET_CHECK_(fd, expected) ({ \
	int assert_fd_ = (fd); \
	off_t assert_offset_ = lseek(assert_fd_, 0, SEEK_CUR); \
	CHECKF(assert_offset_ == (off_t) (expected), \
			"fd %d is at offset %jd, expected %jd", assert_fd_, \
			(intmax_t) assert_offset_, (intmax_t) (expected)); \
})

// Compiled like ASSERTF: under NDEBUG nothing runs, not even the lseek.
#ifdef NDEBUG
#define ASSERT_OFFSET(fd, expected) \
	((void) sizeof(ASSERT_OFFSET_CHECK_(fd, expected), 0))
#else
#define ASSERT_OFFSET(fd, expected) ASSERT_OFFSET_CHECK_(fd, expected)
#endif

// === Interface ===

struct Log lopen_read(char *path, uint64_t blocks)
{
	return lopen(path, /*append*/false, blocks);
}

struct Log lopen_append(char *path, uint64_t blocks)
{
	struct Log log = lopen(path, /*append*/true, blocks);

	// discover the actual log tail
	struct RecordHeader rheader;
	uint8_t rbuf[MAX_PAYLOAD];
	while (1) {
		int read_result = lread_record(&log, &rheader, rbuf);
		if (read_result == 0)
			continue; // skip over a valid record
		else if (read_result == -1)
			// the log is already rewound in lread_record
			break; // the first invalid records marks the tail of the log
		else if (read_result == -2) { // verify a large payload record
			// the offset to reset to if payload CRC verification fails
			uint64_t record_offset = log.roffset - (RHEADER_SIZE + MAX_PAYLOAD);
			// process large payload in full
			uint32_t crc = crc32c_ext(CRC32C_INIT, rbuf, MAX_PAYLOAD);
			for (size_t count = rheader.plen - MAX_PAYLOAD; count > 0;) {
				size_t chunk_size = count < MAX_PAYLOAD ? count : MAX_PAYLOAD;
				lread(&log, rbuf, chunk_size);
				crc = crc32c_ext(crc, rbuf, chunk_size);
				count -= chunk_size;
			}
			crc = crc32c_fin(crc);
			if (crc != rheader.pcrc) {
				// recover reports data corruption, which is only detected
				// for data before eoffset, skipped in append-open.
				int res = recover(&log, record_offset);
				ASSERTF(res == -1,
						"recover cannot report corruption in lopen_append");
				break; // invalid payload CRC
			}
		} else
			// Data corruption before eoffset is another possibility,
			// unreachable here.
			ASSERTF(false, "unexpected lread_record result %d at offset %" PRIu64,
					read_result, log.roffset);
	}

	return log;
}

struct Log lopen(char *path, bool append, uint64_t blocks)
{
	if (blocks > 0) {
		CHECKF(blocks >= 2,
				"log file requires at least 2 blocks, got %" PRIu64, blocks);
		CHECKF(blocks <= (uint64_t) INT64_MAX / BSIZE,
				"log file size %" PRIu64 " blocks overflows off_t", blocks);
	}

	int flags = O_RDWR | O_DIRECT | (blocks > 0 ? O_CREAT : 0);
	mode_t mode = 0640; // user can write & read, group can read
	int fd = open(path, flags, mode);
	if (fd == -1)
	{
		fprintf(stderr, "failed to open log: %s\n", path);
		perror("open");
		exit(1);
	}

	uint8_t *buf;
	struct stat sb;
	if (fstat(fd, &sb) == -1) {
		perror("fstat");
		exit(1);
	}
	if (blocks == 0) {
		if (!S_ISBLK(sb.st_mode)) {
			fprintf(stderr, "%s is not a block device\n", path);
			exit(1);
		}
		int block_size;
		if (ioctl(fd, BLKSSZGET, &block_size) == -1)
		{
			perror("failed to get logical block size");
			exit(1);
		}
		printf("logical block size: %d\n", block_size);

		struct statx stats;
		if (statx(AT_FDCWD, path, 0, STATX_DIOALIGN, &stats) == -1) {
			perror("failed to get O_DIRECT alignment requirements");
			exit(1);
		}
		if (stats.stx_dio_mem_align == 0) {
			printf("direct I/O is not supported for %s\n", path);
			exit(2);
		}
		printf("DIO buffer alignment: %d\n", stats.stx_dio_mem_align);
		printf("DIO offset alignement: %d\n", stats.stx_dio_offset_align);

		size_t align = stats.stx_dio_mem_align;
		if (align < (size_t) block_size)
			align = (size_t) block_size;
		buf = (uint8_t *) aligned_alloc(align, BSIZE);
		intptr_t bufptr_int = (intptr_t) buf;
		printf("buffer address: 0x%lx\n", bufptr_int);

		// Verify direct I/O requirements:
		// buffer size must be mutliple of block size
		ASSERTF(BSIZE % block_size == 0,
				"BSIZE %d is not a multiple of block size %d", BSIZE, block_size);
		// buffer must be aligned at the block size
		ASSERTF((bufptr_int & (block_size - 1)) == 0,
				"buffer %p is not aligned to block size %d", (void *) buf, block_size);
	} else {
		if (!S_ISREG(sb.st_mode)) {
			fprintf(stderr, "%s is not a regular file\n", path);
			exit(1);
		}
		if (sb.st_size < BSIZE) {
			if (fallocate(fd, 0, 0, (off_t) (blocks * BSIZE)) == -1) {
				perror("failed to allocate log file");
				exit(1);
			}
			sb.st_size = (off_t) (blocks * BSIZE);
		}
		buf = (uint8_t *) aligned_alloc(BSIZE, BSIZE);
	}
	if (buf == NULL) {
		perror("failed to allocate the log buffer");
		exit(1);
	}

	struct Header header;
	bread(fd, buf);
	bool new_log = parse_header(buf, &header) == -1;
	if (new_log) {
		printf("magic mismatch, preparing a new log device\n");

		uint64_t device_blocks;
		if (blocks == 0) {
			unsigned long long device_bytes;
			if (ioctl(fd, BLKGETSIZE64, &device_bytes) == -1)
			{
				perror("failed to get the size of the log device");
				exit(1);
			}
			printf("device size: %llu bytes\n", device_bytes);
			device_blocks = device_bytes / BSIZE;
			CHECKF(device_blocks >= 2,
					"block device size %" PRIu64 " blocks is too small (minimum 2)",
					device_blocks);
		} else {
			if ((uint64_t) sb.st_size < blocks * BSIZE) {
				if (fallocate(fd, 0, 0, (off_t) (blocks * BSIZE)) == -1) {
					perror("failed to allocate log file");
					exit(1);
				}
			}
			device_blocks = blocks;
		}

		// FIXME this assumes that the block size does not change
		// The size can be recorded in bytes but this does not
		// address the issue of being able to read the entirety of
		// the file after a block size change (if the new size is
		// not a multiple of the block size anymore).
		initialize_header(buf, device_blocks);
		parse_header(buf, &header);
		ASSERTF(header.ioffset == BSIZE
				&& header.soffset == BSIZE
				&& header.eoffset == BSIZE,
				"new header offsets: ioffset %" PRIu64 ", soffset %" PRIu64
				", eoffset %" PRIu64 ", expected %d",
				header.ioffset, header.soffset, header.eoffset, BSIZE);

		bseek(fd, 0);
		ASSERT_OFFSET(fd, 0);
		bwrite(fd, buf);
		if (fsync(fd) == -1) {
			perror("fsyncing new header failed");
			exit(1);
		}

		printf("written the log device header block\n");
	}
	ASSERTF(header.ioffset % BSIZE == 0, "ioffset %" PRIu64 ", BSIZE %d",
			header.ioffset, BSIZE);
	ASSERTF(header.soffset % BSIZE == 0, "soffset %" PRIu64 ", BSIZE %d",
			header.soffset, BSIZE);
	// start in mode with the recovery flag unset, unless the log is newly
	// initialized
	struct Log log = { header, fd, buf, /*read_mode*/true, append ? header.eoffset : header.soffset, new_log };
	bseek(fd, log.roffset);
	bread(fd, buf);
	return log;
}

void encode_rheader(uint8_t *buf, uint32_t iseq, uint32_t irnd, const void *bytes, uint32_t count)
{
	uint8_t *bp = buf;
	bp = writeu32le(bp, iseq);
	bp = writeu32le(bp, irnd);
	bp = writeu32le(bp, count);
	bp = writeu32le(bp, crc32c(buf, HCRC_OFFSET));
	bp = writeu32le(bp, crc32c(bytes, count));
}

void lappend_record(struct Log *log, const void *payload, size_t count)
{
	ASSERTF(log->recovered, "Recovery must precede appends");
	ASSERTF(count > 0, "record payload length %zu", count);
	CHECKF(count <= UINT32_MAX,
			"record payload length %zu does not fit in the record header", count);
	uint8_t hbuf[RHEADER_SIZE];
	encode_rheader(hbuf, log->header.iseq, log->header.irnd, payload, (uint32_t) count);
	lappend(log, hbuf, RHEADER_SIZE);
	lappend(log, payload, count);
}

void lappend(struct Log *log, const void *data, size_t count)
{
	ASSERTF(log->recovered, "Log must be recovered to append data");
	ASSERTF(count > 0, "append length %zu", count);
	CHECKF(count <= PTRDIFF_MAX, "append length %zu", count);

	uint64_t initial_eoffset = log->header.eoffset;
	if (log->read_mode) {
		if (log->header.eoffset / BSIZE != log->roffset / BSIZE) {
			// seek and refill the buffer if the write block differs from the
			// read block
			bseek(log->fd, log->header.eoffset);
			bread(log->fd, log->buf);
		}
		bseek(log->fd, log->header.eoffset);
		log->read_mode = false;
	}

	ASSERT_OFFSET(log->fd, log->header.eoffset / BSIZE * BSIZE);

	append(log->fd, log->buf, &log->header.eoffset, data, count);
	printf("initial_eoffset: %ld, eoffset: %ld\n", initial_eoffset, log->header.eoffset);
	ASSERTF(log->header.eoffset == initial_eoffset + count,
			"Log tails must be advanced by the payload size");
}

void lfsync(struct Log log)
{
	// flush the current block if not full
	// a full block is flushed on append
	// unless in read mode
	if (!log.read_mode && log.header.eoffset % BSIZE != 0) {
		printf("persisting log until %ld\n", log.header.eoffset);
		bwrite(log.fd, log.buf);
		bseek(log.fd, log.header.eoffset); // restore the write offset
	}

	if (!log.read_mode) {
		ASSERT_OFFSET(log.fd, log.header.eoffset / BSIZE * BSIZE);
	} else {
		ASSERT_OFFSET(log.fd, (log.roffset / BSIZE + 1) * BSIZE);
	}

	if (fsync(log.fd) == -1) {
		perror("lfscyn");
		exit(1);
	}
}

int recover(struct Log *log, uint64_t offset)
{
	if (offset < log->header.eoffset) {
		printf("data corruption is detected for the record at %ld, which"
				" precedes the persisted log tail %ld\n",
				offset, log->header.eoffset);
		return -3;
	}

	bseek(log->fd, offset); // seek to the current block
	if (log->roffset / BSIZE != offset / BSIZE) {
		bread(log->fd, log->buf); // buffer if different block
		bseek(log->fd, offset); // re-position seek for appends
	}
	ASSERT_OFFSET(log->fd, offset / BSIZE * BSIZE);

	if (offset > log->header.eoffset) {
		printf("advancing log tail from %ld to discovered %ld\n",
				log->header.eoffset, offset);
		log->header.eoffset = offset;
	}

	// transition to append mode
	log->read_mode = false;
	log->recovered = true;
	return -1;
}

// Buffer the block at offset and position the file descriptor offset at the
// next block so subsequent reads don't require a seek. In append mode
// (read_mode unset) the buffer holds a dirty tail block, which must be
// persisted before buffering another block. In read mode the buffer always
// holds already persisted clean block that can be discarded.
void lrewind(struct Log *log, uint64_t offset)
{
	printf("rewinding to %ld\n", offset);
	// persist the current block if transitioning from read mode
	if (!log->read_mode) {
		if (log->header.eoffset % BSIZE != 0) {
			// flush a dirty block if started
			bwrite(log->fd, log->buf);
		}
	}

	bseek(log->fd, offset);
	bread(log->fd, log->buf);
	ASSERT_OFFSET(log->fd, (offset / BSIZE + 1) * BSIZE);

	log->read_mode = true;
	log->roffset = offset;
}

void lread(struct Log *log, void *buf, size_t count)
{
	CHECKF(count <= PTRDIFF_MAX, "read length %zu", count);
	ASSERTF(log->read_mode, "log must be set to read mode via lrewind "
			"(eoffset %" PRIu64 ")", log->header.eoffset);
	uint8_t *dst = buf;
	while (count > 0) {
		size_t buf_offset = log->roffset % BSIZE;
		size_t buf_bytes = BSIZE - buf_offset;
		ASSERTF(buf_offset + buf_bytes == BSIZE,
				"buffer offset %zu + bytes %zu != %d", buf_offset, buf_bytes, BSIZE);
		size_t to_read = count < buf_bytes ? count : buf_bytes;
		ASSERTF(buf_offset + to_read <= BSIZE,
				"buffer offset %zu + read %zu exceeds %d", buf_offset, to_read, BSIZE);
		memcpy(dst, log->buf + buf_offset, to_read);
		log->roffset += to_read;
		count -= to_read;
		dst += to_read;
		if (to_read == buf_bytes) {
			bread(log->fd, log->buf);
		}
	}
	ASSERTF(count == 0, "%zu bytes left unread at offset %" PRIu64,
			count, log->roffset);
}

void parse_rheader(const uint8_t *buf, struct RecordHeader *header)
{
	const uint8_t* bp = buf;
	bp = readu32le(bp, &header->iseq);
	bp = readu32le(bp, &header->irnd);
	bp = readu32le(bp, &header->plen);
	bp = readu32le(bp, &header->hcrc);
	bp = readu32le(bp, &header->pcrc);
	ASSERTF(bp - buf == RHEADER_SIZE, "parsed %td record header bytes, expected %zu",
			bp - buf, RHEADER_SIZE);
}

// When no valid record is read (the return value is -1), the buffer is
// guaranteed to hold the data of the block that contains the log tail (pointed
// to by roffset).
int lread_record(struct Log *log, struct RecordHeader *rheader, void *buf)
{
	ASSERTF(log->read_mode, "log must be set to read mode via lrewind "
			"(eoffset %" PRIu64 ")", log->header.eoffset);
	uint64_t record_offset = log->roffset;
	uint8_t header_buf[RHEADER_SIZE];
	lread(log, header_buf, RHEADER_SIZE);
	parse_rheader(header_buf, rheader);
	uint32_t crc = crc32c(header_buf, HCRC_OFFSET);
	if (rheader->hcrc != crc) {
		printf("record header CRC mismatch at %ld: recorded 0x%02X, "
				"computed 0x%02X\n", record_offset, rheader->hcrc, crc);
		return recover(log, log->roffset - RHEADER_SIZE);
	}
	ASSERTF(rheader->irnd != 0, "record at %" PRIu64 ": iseq %" PRIu32
			", plen %" PRIu32, record_offset, rheader->iseq, rheader->plen);
	ASSERTF(rheader->plen != 0, "record at %" PRIu64 ": iseq %" PRIu32
			", irnd 0x%08" PRIX32, record_offset, rheader->iseq, rheader->irnd);

	if (log->header.iseq != rheader->iseq
			|| log->header.irnd != rheader->irnd) {
		printf("record incarnation mismatch at %ld: "
				"expected (%u, 0x%08X), "
				"actual (%u, 0x%08X)\n",
				record_offset,
				log->header.iseq, log->header.irnd,
				rheader->iseq, rheader->irnd);
		return recover(log, log->roffset - RHEADER_SIZE);
	}

	// Return the first chunk of the payload without computing CRC.
	if (rheader->plen > MAX_PAYLOAD) {
		lread(log, buf, MAX_PAYLOAD);
		return -2;
	}

	lread(log, buf, rheader->plen);
	uint32_t pcrc = crc32c(buf, rheader->plen);
	if (rheader->pcrc != pcrc) {
		printf("payload CRC mismatch at %ld: recorded 0x%02X, "
				"computed 0x%02X\n",
				record_offset, rheader->pcrc, pcrc);
		return recover(log, log->roffset - RHEADER_SIZE - rheader->plen);
	}

	return 0;
}

void lclose(struct Log log)
{
	// TODO the assertions must conssider circular offsets
	ASSERTF(log.header.ioffset >= BSIZE
			&& log.header.ioffset % BSIZE == 0,
			"ioffset %" PRIu64 ", BSIZE %d", log.header.ioffset, BSIZE);
	ASSERTF(log.header.soffset >= log.header.ioffset
			&& log.header.soffset % BSIZE == 0,
			"soffset %" PRIu64 ", ioffset %" PRIu64 ", BSIZE %d",
			log.header.soffset, log.header.ioffset, BSIZE);
	ASSERTF(log.header.eoffset >= log.header.soffset,
			"eoffset %" PRIu64 ", soffset %" PRIu64,
			log.header.eoffset, log.header.soffset);

	// flush the current block if started
	// unless in read mode
	if (!log.read_mode && log.header.eoffset % BSIZE != 0) {
		bseek(log.fd, log.header.eoffset);
		bwrite(log.fd, log.buf);
	}

	// update header CRC and flush
	memset(log.buf, 0, BSIZE);
	write_header(log.buf, log.header);
	log.header.crc = crc32c(log.buf, CRC_OFFSET);
	writeu32le(log.buf + CRC_OFFSET, log.header.crc);
	bseek(log.fd, 0);
	bwrite(log.fd, log.buf);

	if (fsync(log.fd) == -1) {
		perror("lclose fsync");
		exit(1);
	}

	printf("final start offset: %lu, end offset: %lu\n",
			log.header.soffset, log.header.eoffset);

	if (close(log.fd) == -1) {
		perror("an error on closing file");
		exit(1);
	}
	free(log.buf);
}

// === Internals ===

int parse_header(const uint8_t *buf, struct Header *header)
{
	if (memcmp(buf, init_header, MAGIC_SIZE) != 0) return -1;
	memcpy(header->magic, buf, MAGIC_SIZE);

	uint32_t crc = crc32c(buf, CRC_OFFSET);
	buf += MAGIC_SIZE;
	header->version = buf[0];
	buf += VERSION_SIZE;

	buf = readu32le(buf, &header->iseq);
	buf = readu32le(buf, &header->irnd);
	buf = readu64le(buf, &header->blocks);
	buf = readu64le(buf, &header->ioffset);
	buf = readu64le(buf, &header->soffset);
	buf = readu64le(buf, &header->eoffset);
	buf = readu32le(buf, &header->crc);

	if (crc != header->crc) {
		fprintf(stderr, "header CRC mismatch: expected 0x%02X, on disk "
				"0x%02X\n", crc, header->crc);
		exit(1);
	}
	// TODO the assertions must conssider circular offsets
	ASSERTF(header->irnd != 0, "header iseq %" PRIu32, header->iseq);
	ASSERTF(header->blocks > 0, "header blocks %" PRIu64, header->blocks);
	ASSERTF(header->ioffset >= BSIZE, "header ioffset %" PRIu64 ", BSIZE %d",
			header->ioffset, BSIZE);
	ASSERTF(header->soffset >= header->ioffset,
			"header soffset %" PRIu64 ", ioffset %" PRIu64,
			header->soffset, header->ioffset);
	ASSERTF(header->eoffset >= header->soffset,
			"header eoffset %" PRIu64 ", soffset %" PRIu64,
			header->eoffset, header->soffset);

	return 0;
}

uint64_t readle(const uint8_t *buf, size_t count)
{
	ASSERTF(count <= sizeof(uint64_t), "read width %zu", count);
	uint64_t res = 0;
	for (size_t i = 0; i < count; i++) {
		res |= (uint64_t) buf[i] << i * 8;
	}
	return res;
}

const uint8_t* readu32le(const uint8_t *buf, uint32_t *i)
{
	*i = (uint32_t) readle(buf, sizeof(uint32_t));
	return buf + sizeof(uint32_t);
}

const uint8_t* readu64le(const uint8_t *buf, uint64_t *i)
{
	*i = readle(buf, sizeof(uint64_t));
	return buf + sizeof(uint64_t);
}

uint32_t crc32c(const void *buf, size_t count)
{
	ASSERTF(count > 0, "CRC length %zu", count);
	return crc32c_fin(crc32c_ext(CRC32C_INIT, buf, count));
}

uint32_t crc32c_ext(uint32_t crc, const void *buf, size_t count)
{
	CHECKF(count <= PTRDIFF_MAX, "CRC length %zu", count);
	const uint8_t *ptr = buf;
	const uint8_t *eptr = ptr + count;

	// process data in growing chunks until 8 byte alignment boundary
	if (ptr + 1 <= eptr && (uintptr_t)ptr & 0x01) {
		crc = crc32c8(crc, *(uint8_t *)ptr++);
	}
	if (ptr + 2 <= eptr && (uintptr_t)ptr & 0x02) {
		crc = crc32c16(crc, *(uint16_t *)ptr);
		ptr += 2;
	}
	if (ptr + 4 <= eptr && (uintptr_t)ptr & 0x04) {
		crc = crc32c32(crc, *(uint32_t *)ptr);
		ptr += 4;
	}

	// main loop
	while (ptr + 8 <= eptr) {
		crc = crc32c64(crc, *(uint64_t *)ptr);
		ptr += 8;
	}

	// process the remaining data in shrinking chunks
	if (ptr + 4 <= eptr) {
		crc = crc32c32(crc, *(uint32_t *)ptr);
		ptr += 4;
	}
	if (ptr + 2 <= eptr) {
		crc = crc32c16(crc, *(uint16_t *)ptr);
		ptr += 2;
	}
	if (ptr + 1 <= eptr) {
		crc = crc32c8(crc, *(uint8_t *)ptr++);
	}

	ASSERTF(ptr == eptr, "CRC consumed %td of %zu bytes",
			ptr - (const uint8_t *) buf, count);

	return crc;
}

uint32_t crc32c_fin(uint32_t crc)
{
	return crc ^ 0xffffffffu;
}

void initialize_header(uint8_t *buf, uint64_t device_blocks)
{
	memset(buf, 0, BSIZE);
	memcpy(buf, init_header, HEADER_SIZE);

	// generate a non-zero incarnation salt
	long r; // long is at least 32 bits
	while ((r = random()) == 0);
	writeu32le(buf + IRND_OFFSET, (uint32_t) r);

	// device size
	writeu64le(buf + BLOCKS_OFFSET, device_blocks);

	// compute CRC from the bytes above
	uint32_t crc = crc32c(buf, CRC_OFFSET);
	printf("initial header CRC: 0x%08X\n", crc);
	writeu32le(buf + CRC_OFFSET, crc);
}

uint8_t* writele(uint8_t *buf, uint64_t val, size_t count)
{
	ASSERTF(count <= sizeof(uint64_t), "write width %zu", count);
	for (size_t i = 0; i < count; i++) {
		buf[i] = (uint8_t) (val >> i * 8);
	}
	return buf + count;
}

uint8_t* writeu32le(uint8_t *buf, uint32_t val)
{
	return writele(buf, val, sizeof(uint32_t));
}

uint8_t* writeu64le(uint8_t *buf, uint64_t val)
{
	return writele(buf, val, sizeof(uint64_t));
}

void write_header(uint8_t *buf, struct Header header) {
	memcpy(buf, init_header, HEADER_SIZE);
	uint8_t *bp = buf;
	bp += MAGIC_SIZE + VERSION_SIZE;
	bp = writeu32le(bp, header.iseq);
	bp = writeu32le(bp, header.irnd);
	bp = writeu64le(bp, header.blocks);
	bp = writeu64le(bp, header.ioffset);
	bp = writeu64le(bp, header.soffset);
	bp = writeu64le(bp, header.eoffset);
	bp = writeu32le(bp, header.crc);
}

// Read one block of data (BSIZE bytes) from fd into buf, which is asummed
// to have a size of at least BSIZE.
void bread(int fd, uint8_t *buf)
{
	ssize_t bytes_read = read(fd, buf, BSIZE);
	if (bytes_read == -1)
	{
		perror("bread");
		exit(1);
	}
	printf("%ld bytes read\n", bytes_read);
	// This generally shouldn't happen, unless the block device is too small or
	// the read was interrupted by a signal.
	CHECKF(bytes_read == BSIZE, "short read on fd %d: %zd of %d bytes",
			fd, bytes_read, BSIZE);
}

// Write one block of data from buf (BSIZE bytes) to fd. The buffer size is
// assumed to be at least BSIZE.
void bwrite(int fd, uint8_t *buf)
{
	printf("writing out buffer\n");
	ssize_t bytes_written = write(fd, buf, BSIZE);
	if (bytes_written == -1) {
		perror("bwrite");
		exit(1);
	}
	CHECKF(bytes_written == BSIZE, "short write on fd %d: %zd of %d bytes",
			fd, bytes_written, BSIZE);
}

// Seek over to the start of the current block.
// Q is lseek no-op if already at the offset?
void bseek(int fd, uint64_t offset)
{
	off_t block_offset = (off_t) (offset / BSIZE * BSIZE);
	off_t old_offset = lseek(fd, 0, SEEK_CUR);
	printf("seek: %ld -> %ld\n", old_offset, block_offset);
	off_t new_offset = lseek(fd, block_offset, SEEK_SET);
	if (new_offset == -1) {
		perror("bseek");
		exit(1);
	}
	ASSERTF(new_offset == block_offset,
			"fd %d seeked to %jd instead of %jd (requested %jd)", fd,
			(intmax_t) new_offset, (intmax_t) block_offset, (intmax_t) offset);
}

// Append count bytes to fd at offset. The buffer is assumed to already contain
// the data up to offset % BSIZE and have the size of exactly BSIZE. The buffer
// is flushed (but not fsynced) when full. A partially filled buffer remains
// not flushed.
void append(int fd, uint8_t *buf, uint64_t *offset, const uint8_t *bytes, size_t count)
{
	while (count > 0) {
		// fill the rest of the buffer
		size_t buf_offset = *offset % BSIZE;
		size_t buf_free = BSIZE - buf_offset;
		ASSERTF(buf_offset + buf_free == BSIZE,
				"buffer offset %zu + free %zu != %d", buf_offset, buf_free, BSIZE);
		// up to buf_free bytes
		size_t to_copy = count < buf_free ? count: buf_free;
		ASSERTF(buf_offset + to_copy <= BSIZE,
				"buffer offset %zu + copy %zu exceeds %d", buf_offset, to_copy, BSIZE);
		// The record payload is copied to the buffer first, which
		// ensures the alignment requirements are specified, but is
		// extra work. If this matters - e.g. object storage where
		// typical records are large and occupy multiple blocks - an
		// extra copy could be avoided by imposing alignment
		// restrictions on the caller
		memcpy(buf + buf_offset, bytes, to_copy);
		// flush the buffer if full
		if (to_copy == buf_free) {
			printf("flushing the block for offset %ld\n", *offset);
			bwrite(fd, buf);
			memset(buf, 0, BSIZE);
		}
		*offset += to_copy;
		count -= to_copy;
		bytes += to_copy;
	}
	ASSERTF(count == 0, "%zu bytes left unappended at offset %" PRIu64,
			count, *offset);
}

bool lempty(struct Log log) {
	ASSERTF(log.recovered, "log must be recovered before checking if empty");
	return log.header.eoffset == log.header.soffset;
}
