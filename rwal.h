#ifndef rwal_h
#define rwal_h

#include <stddef.h>
#include <stdint.h>

/*
   LOG FORMAT

   All reads and writes are multiples of and memory aligned to the physical
   block size - a requirement imposed by O_DIRECT. WAL is written and read in
   logical blocks (further referred to as "block"), at least as large as the
   physical block. Block zero is reserved for the log header and any future
   extensions, such as index. The remaining blocks are used for WAL records
   written sequentially. The header fits within a single *physical* block which
   is assumed to be written atomically by the storage device. The records are
   allowed to be split across block boundaries. The record blocks are treated
   as continuous circular space without padding. Upon reaching the end of the
   last block, the data continues at the beginning of the first block.

   HEADER LAYOUT
 */

#define MAGIC_SIZE 3
#define VERSION_SIZE 1
#define IRND_SIZE 4
#define IRND_OFFSET 8
#define BLOCKS_OFFSET 12
#define CRC_OFFSET 44
#define HEADER_SIZE 48

struct Header {
	/* 0:  */	char magic[MAGIC_SIZE];
	/* 3:  */	uint8_t version;	// version (currently 1)
	/* 4:  */	uint32_t iseq;		// incarnation sequence number
	/* 8:  */	uint32_t irnd;		// random incarnation salt
	/* 12: */	uint64_t blocks;	// size of the device in blocks
	/* 20: */	uint64_t ioffset;	// starting incarnation offset
	/* 28: */	uint64_t soffset;	// log start offset
	/* 36: */	uint64_t eoffset;	// log end offset
	/* 44: */	uint32_t crc;		// CRC32C covering bytes [0..44)
	/* 48:		zero padding until the end of the block */
};

/*
   Multi-byte values are stored in little-endian byte order. Given that
   most contemporary CPU architectures are LE, it allows for a future
   optimization to rely on the native byte order.

   LOG SEMANTICS

   The magic identifies the data as RWAL. The version (currently 1) controls
   both the header and the record format. A change in format requires
   checkpointing log data, truncating the log and rewriting the header.

   The start offset points to the first record in the log, which is equal or
   higher than the incarnation offset, both are block-aligned. End offset
   points to the offset after the last record. When the log is initialized all
   three offsets point to the beginning of the first block. Start and end
   offsets are equal only when the log is empty. The offsets are calculated
   from the beginning of the log, not from the beginning of first data block.

   The header is not updated on each append - in a steady state the current end
   offset is tracked in memory. The on-disk value is out of date - log contains
   record data until at least the end offset recorded in the header. After
   restart, to find the next append offset, the application must read the log
   starting from the header end offset until the first invalid record. The end
   offset allows to find the append position without reprocessing the log from
   the beginning.

   Valid log records must match the log incarnation identified by an
   incremented sequence number combined with a salt (non-zero and randomized
   each incarnation), that prevents collisions on a wraparound. The initial
   incarnation is 0. Log truncation starts a new incarnation, which invalidates
   existing records, treated as free space that can be overridden.

   A prefix of the log checkpointed by the application can be trimmed, which
   moves the start offset without introducing a new incarnation or freeing up
   space, reducing the number of log records to be reprocessed. The incarnation
   offset delimits records from the current incarnation and is equal to the
   start offset when it began. When the end offset reaches the incarnation
   offset, the log must be fully truncated.

   CRC detects the log header corruption and is computed from all preceding
   bytes.

   RECORD LAYOUT
   */

# define HCRC_OFFSET 12

struct RecordHeader {
   /* 0: */		uint32_t iseq;	// incarnation sequence number
   /* 4: */		uint32_t irnd;	// random incarnation salt
   /* 8: */		uint32_t plen;	// payload length up to 4Gib
   /* 12: */	uint32_t hcrc;	// header CRC
   /* 16: */	uint32_t pcrc;	// payload CRC
   /* 20:		plen bytes */
};

#define RHEADER_SIZE sizeof(struct RecordHeader)

// Maximum payload size that can be read as a record in one lread_record call.
// Applications that make use of larger payloads are required to read the rest
// of the payload separately via one or more lread call and are responsible for
// CRC verification. The length of the payload that can be stored is limited by
// the size of RecordHeader.plen.
#define MAX_PAYLOAD 65536 // 64KiB

/*
   The header CRC checksum allows to detect when a record header was written
   partially, for example when it's split across consecutive blocks. It's
   computed from all preceding record header bytes, importantly including
   payload length, and must be verified before reading the record payload.

   Similarly, the payload CRC allows to detect incomplete writes of the
   payload, making it safe to write over block boundaries.

   INVARIANTS

   - An initial header is durable before any records are appended.
   - Record appends are durable before header.
   - An updated header is durable on a new incarnation.
   - An application must durably checkpoint the data before trimming or
   truncating the log.
   - Records from the current incarnation are never overwritten.
 */

#define BSIZE 4096 // WAL logical block size in bytes

extern const uint8_t init_header[];

struct Log {
	struct Header header;
	int fd;
	uint8_t *buf;
	// false when appending, in which case roffset is meaningless
	bool read_mode;
	uint64_t roffset;
	bool recovered;
};

// Open an existing or initialize a new log. Once opened, the log data is
// typically processed in its entirety first before writing anything (e.g.
// ARIES-style recovery in databases), which is served by lopen_read.
// Alternatively the log opened with lopen_append can be appended to directly
// (e.g. a message log where WAL is the primary storage). In both cases the
// head of the log needs to be discovered first before any appends can be
// accepted. eoffset in the log header is not updated on each append and is
// stale. Replay combines reading of records starting from soffset with tail
// discovery. Opening log in append mode minimizes the amount of data that
// needs to be read to discover the tail by starting at eoffset and discarding
// the record data.
// In a real system it would make sense to be
// defensive and require to request initialization
// of new log device explicitly.

// Pass blocks == 0 to open an existing block device (never creates a file and
// fails if path is not a block device). Pass blocks >= 2 to open or create a
// regular log file (allocating blocks BSIZE blocks when initializing a new
// log; fails if path is not a regular file).

// Open the log for initial replay of record data.
struct Log lopen_read(char *path, uint64_t blocks);
// Open the log directly for appending.
struct Log lopen_append(char *path, uint64_t blocks);

// Serialize payload into a record, computing the header.
void lappend_record(struct Log *log, const void *payload, size_t count);
// Append already serialized record data directly.
void lappend(struct Log *log, const void *data, size_t count);
// Append data from socket, assuming the header is appended already or is a
// part of the data stream.
void lappend_from(struct Log *log, int fd_in, size_t count);
// Flush the buffer and disk cache.
void lfsync(struct Log log);
// Enter the read mode starting at the offset.
// TODO support logical record offset instead?
void lrewind(struct Log *log, uint64_t offset);
void lread(struct Log *log, void *buf, size_t count);

// Read a record's header and payload at the current roffset.
// buf must be large enough to hold the record payload, possibly exceeding BSIZE.
// The log must be in read mode, either via lopen_read or lrewind.
// Returns 0 on success, -1 on reaching the log tail, -2 on a record with large
// payload that must be read using lread and verified by the caller, -3 on
// corruption detected before a previously persisted log tail.
int lread_record(struct Log *log, struct RecordHeader *rheader, void *buf);

// Discards the log data until the offset.
void ltruncate(struct Log *log, uint64_t offset);
// Fsync the log and free the resources.
void lclose(struct Log log);
// true if the file has no data
bool lempty(struct Log log);

// CRC routines for caller verification of large payloads.
#define CRC32C_INIT 0xffffffffu
uint32_t crc32c_ext(uint32_t crc, const void *buf, size_t count);
uint32_t crc32c_fin(uint32_t crc);

#endif
