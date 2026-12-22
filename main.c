#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "assertf.h"
#include "rwal.h"
#include "rwal_internal.h"

#define MAX_RECORD 1024

// returns next LSN
int read_records_from(struct Log *log, int lsn, uint64_t offset);

void printhex(const char* label, const char *buf, int count);
void print_header(struct Header header);
void print_record(uint64_t offset, int lsn, struct RecordHeader header, char *payload);

int main(int argc, char *argv[])
{
	if (argc < 2 || argc > 3) {
		fprintf(stderr, "usage: %s <blockdev> | %s <file> <blocks>\n",
				argv[0], argv[0]);
		exit(1);
	}

	uint64_t blocks = 0;
	if (argc == 3) {
		errno = 0;
		char *end;
		unsigned long long parsed = strtoull(argv[2], &end, 10);
		if (argv[2][0] < '0' || argv[2][0] > '9' || *end != '\0'
				|| errno == ERANGE || parsed < 2
				|| parsed > (uint64_t) INT64_MAX / BSIZE) {
			fprintf(stderr, "invalid block count: %s\n", argv[2]);
			exit(1);
		}
		blocks = parsed;
	}

	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) == -1) {
		perror("failed to get clock time for random seed");
		exit(1);
	}
	srandom(ts.tv_nsec);

	struct Log log = lopen_append(argv[1], blocks);
	print_header(log.header);

	printf("reading existing records starting at %ld\n", log.header.soffset);
	int lsn = read_records_from(&log, 0/*lsn*/, log.header.soffset);
	printf("roffset: %ld, eoffset: %ld\n", log.roffset, log.header.eoffset);

	// append two records
	char record1[] = { 0xde, 0xad, 0xbe, 0xef };
	const int plen = sizeof(record1);
	lappend_record(&log, record1, sizeof(record1));
	char record2[] = { 0xca, 0xfe, 0xba, 0xbe };
	ASSERTF(sizeof(record2) == plen, "record2 length %zu, record1 length %d",
			sizeof(record2), plen);
	lappend_record(&log, record2, sizeof(record2));
	lfsync(log);

	// read the records back
	int record_len = RHEADER_SIZE + plen;
	uint64_t record_offset = log.header.eoffset - 2 * record_len;
	lsn = read_records_from(&log, lsn, record_offset);

	// append and then read another record
	char record3[] = { 0xc0, 0xff, 0xee };
	lappend_record(&log, record3, sizeof(record3));
	record_len = RHEADER_SIZE + sizeof(record3);
	record_offset = log.header.eoffset - record_len;
	lsn = read_records_from(&log, lsn, record_offset);
	printf("roffset: %ld, eoffset: %ld\n", log.roffset, log.header.eoffset);

	lclose(log);
}

int read_records_from(struct Log *log, int lsn, uint64_t offset)
{
	printf("reading records at %ld starting from %d\n", offset, lsn);
	struct RecordHeader rheader;
	char rbuf[MAX_RECORD];

	if ((int64_t) offset != log->roffset) {
		lrewind(log, offset);
	}
	int res;
	while((res = lread_record(log, &rheader, rbuf)) == 0) {
		uint64_t record_offset = log->roffset - RHEADER_SIZE - rheader.plen;
		print_record(record_offset, lsn++, rheader, rbuf);
	}
	ASSERTF(res != -2, "no large record payloads are expected");
	if (res == -3) abort(); // data corruption is detected
	return lsn;
}

void printhex(const char *label, const char *buf, int count)
{
	printf("%s: ", label);
	for (int i = 0; i < count; i++)
	{
		printf("0x%02X ", (unsigned char) buf[i]);
	}
	putchar('\n');
}

#define COLOR_GREEN "\x1b[32m"
#define COLOR_BLUE "\x1b[34m"
#define COLOR_MAGENTA "\x1b[35m"
#define COLOR_RESET "\x1b[0m"

void print_header(struct Header header)
{
	printf(COLOR_MAGENTA);
	printf("===WAL Header===\n");
	printf("magic: %3s\n", header.magic);
	printf("iseq: %d\n", header.iseq);
	printhex("irnd", (char *)&header.irnd, sizeof(header.irnd));
	printf("blocks: %ld, (log size %ld bytes)\n", header.blocks,
			header.blocks * BSIZE);
	printf("ioffset: %ld\n", header.ioffset);
	printf("soffset: %ld\n", header.soffset);
	printf("eoffset: %ld\n", header.eoffset);
	printhex("crc", (char *)&header.crc, sizeof(header.crc));
	printf("================\n");
	printf(COLOR_RESET);
}

void print_record(uint64_t offset, int lsn, struct RecordHeader header, char *payload)
{
	if (lsn & 1)
		printf(COLOR_GREEN);
	else
		printf(COLOR_BLUE);
	printf("-- %-6lu: record %06d-\n", offset, lsn);
	printf("iseq: %d\n", header.iseq);
	printhex("irnd", (char*)&header.irnd, sizeof(header.irnd));
	printf("plen: %d\n", header.plen);
	printhex("hcrc", (char*)&header.hcrc, sizeof(header.hcrc));
	printhex("pcrc", (char*)&header.pcrc, sizeof(header.pcrc));
	printhex("payload", payload, header.plen);
	printf("----------------\n");
	printf(COLOR_RESET);
}
