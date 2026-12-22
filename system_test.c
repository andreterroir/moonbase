#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "assertf.h"
#include "rwal.h"
#include "unity/unity.h"

// required by unity
void setUp() {}
void tearDown() {}

char test_dir[] = "/tmp/rwal-systest-XXXXXX";

char *test_file(const char *test_name);
void cleanup(char *log_file);
void overwrite(char *log_file, char *buf, size_t count, off_t offset);

void _initialize_read_reopen_append()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_read(log_file);
	TEST_ASSERT_TRUE(lempty(log));
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_append(log_file);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	cleanup(log_file);
}

void _initialize_append_reopen_read()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_read(log_file);
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	TEST_ASSERT_TRUE(lempty(log));
	lclose(log);

	cleanup(log_file);
}

void _append_within_first_block()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
	int rcount = 5;
	char payload[80];
	for (int i = 0; i < rcount; i++) lappend_record(&log, payload, sizeof payload);
	lclose(log);

	log = lopen_append(log_file);
	lrewind(&log, log.header.soffset);
	struct RecordHeader rheader;
	int n = 0;
	while (lread_record(&log, &rheader, payload) != -1) n++;
	TEST_ASSERT_EQUAL(rcount, n);

	lclose(log);

	cleanup(log_file);
}

void _recover_within_first_block()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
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
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file);
	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);
	TEST_ASSERT_EQUAL(-1, log.roffset);

	cleanup(log_file);
}

void _append_split_header()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
	int plen = 388;
	int rcount = 10;
	for (int i = 0; i < rcount; i++) {
		char payload[plen];
		memset(payload, 0xA0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	int existing_bytes = (RHEADER_SIZE + plen) * rcount;
	// the header of the next appended record is split across blocks
	ASSERTF(existing_bytes < BSIZE, "existing records %d bytes, block %d",
			existing_bytes, BSIZE);
	ASSERTF(existing_bytes + RHEADER_SIZE > BSIZE,
			"next header must straddle the block: existing %d + header %zu <= %d",
			existing_bytes, RHEADER_SIZE, BSIZE);

	char new_record[] = { 0xde, 0xad, 0xbe, 0xef };
	lappend_record(&log, new_record, sizeof new_record);
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file);
	struct RecordHeader rheader;
	char payload[4096];
	int n = 0;
	while (lread_record(&log, &rheader, payload) != -1) {
		n++;
		if (n == rcount + 1) {
			TEST_ASSERT_EQUAL_MEMORY(payload, new_record, rheader.plen);
		}
	}
	// the newly appended record is readable
	TEST_ASSERT_EQUAL(rcount + 1, n);

	cleanup(log_file);
}

void _append_split_payload()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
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
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file);
	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	cleanup(log_file);
}

void _append_multiblock_payload()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file);
	const int nblocks = 10; // 9 data blocks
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
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file);
	int n = 0;
	struct RecordHeader rheader;
	char payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	cleanup(log_file);
}

void _fsync_mid_read()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	char buf[6000]; // a large record that spills into the second block
	lappend_record(&log, buf, sizeof(buf));

	// rewind back to the beginning without reading the record
	printf("rewinding\n");
	lrewind(&log, log.header.soffset);

	lfsync(log);

	// rewind back
	lrewind(&log, log.header.soffset);

	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(0, lread_record(&log, &rheader, buf));

	cleanup(log_file);
}

void _close_mid_read()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	char buf[6000]; // a large record that spills into the second block
	lappend_record(&log, buf, sizeof(buf));

	// rewind back to the beginning without reading the record
	lrewind(&log, log.header.soffset);

	lclose(log);

	// reopen at the beginning
	log = lopen_read(log_file);

	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(0, lread_record(&log, &rheader, buf));

	cleanup(log_file);
}

void _rewind_within_block()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	// append records within block
	char buf[256];
	lappend_record(&log, buf, sizeof(buf));
	lappend_record(&log, buf, sizeof(buf));
	lappend_record(&log, buf, sizeof(buf));

	lrewind(&log, log.header.soffset);
	lclose(log);

	log = lopen_read(log_file);

	struct RecordHeader rheader;
	int record_count = 0;
	while (lread_record(&log, &rheader, buf) != -1) record_count++;
	TEST_ASSERT_EQUAL(3, record_count);

	lclose(log);

	cleanup(log_file);
}

void _rewind_to_new_block()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	// append a record that fits the block exactly
	char buf[BSIZE - RHEADER_SIZE];
	lappend_record(&log, buf, sizeof(buf));

	// rewind to the beginning of the second data block
	ASSERTF(log.header.eoffset == 2 * BSIZE,
			"Log tail is expected to be"
			"at the beginning of the second block");
	lrewind(&log, 2 * BSIZE);
	lclose(log);

	cleanup(log_file);
}

void _corrupted_rheader()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	char buf[80];
	lappend_record(&log, buf, sizeof(buf));
	lclose(log);

	overwrite(log_file, buf, RHEADER_SIZE, log.header.soffset);

	log = lopen_read(log_file);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-3, lread_record(&log, &rheader, buf));
	TEST_ASSERT_EQUAL(false, log.recovered);

	cleanup(log_file);
}

void _corrupted_payload()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	char buf[80];
	lappend_record(&log, buf, sizeof(buf));
	lclose(log);

	// override the payload bytes 0..10 with bytes 20..30
	overwrite(log_file, buf + 20, 10, log.header.soffset + RHEADER_SIZE);

	log = lopen_read(log_file);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-3, lread_record(&log, &rheader, buf));
	TEST_ASSERT_EQUAL(false, log.recovered);

	cleanup(log_file);
}

int main()
{
	UNITY_BEGIN();
	if (mkdtemp(test_dir) == NULL) {
		perror("mkdtemp");
		TEST_FAIL_MESSAGE("failed to create the test directory");
	}

	// TODO run tests with a file and a block device

	RUN_TEST(_initialize_read_reopen_append);
	RUN_TEST(_initialize_append_reopen_read);
	RUN_TEST(_append_within_first_block);
	RUN_TEST(_recover_within_first_block);
	RUN_TEST(_append_split_header);
	RUN_TEST(_append_split_payload);
	RUN_TEST(_append_multiblock_payload);
	RUN_TEST(_fsync_mid_read);
	RUN_TEST(_close_mid_read);
	RUN_TEST(_rewind_within_block);
	RUN_TEST(_rewind_to_new_block);
	RUN_TEST(_corrupted_rheader);
	//RUN_TEST(_corrupted_incarnation);
	RUN_TEST(_corrupted_payload);

	if (rmdir(test_dir) == -1) {
		perror("rmdir");
		TEST_FAIL_MESSAGE("failed to remove the test directory");
	}

	return UNITY_END();
}

char *test_file(const char *test_name)
{
	size_t test_len = strlen(test_name);
	// '\0' is included into sizeof twice
	size_t path_len = sizeof(test_dir) + test_len + sizeof("/.wal") - 1;
	char *path = malloc(path_len);
	sprintf(path, "%s/%s.wal", test_dir, test_name);
	ASSERTF(strlen(path) + 1 == path_len, "test path %s is %zu bytes, expected %zu",
			path, strlen(path) + 1, path_len);
	return path;
}

void cleanup(char *log_file)
{
	unlink(log_file);
	free(log_file);
}

void overwrite(char *log_file, char *buf, size_t count, off_t offset) {
	int fd = open(log_file, O_RDWR);
	if (fd == -1) {
		perror("open");
		TEST_FAIL_MESSAGE("failed to reopen log file");
	}

	// override record header the prefix of its payload
	if (pwrite(fd, buf, count, offset) == -1) {
		perror("pwrite");
		TEST_FAIL_MESSAGE("failed to write to the log file");
	}
	if (fsync(fd) == -1) {
		perror("fsync");
		TEST_FAIL_MESSAGE("failed to fsync the log file");
	}
	if (close(fd) == -1) {
		perror("close");
		TEST_FAIL_MESSAGE("failed to close the log file");
	}
}
