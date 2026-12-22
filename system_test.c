#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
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
void overwrite(char *log_file, const void *buf, size_t count, uint64_t offset);

void _initialize_read_reopen_append()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_read(log_file, 96);
	TEST_ASSERT_TRUE(lempty(log));
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_append(log_file, 96);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	cleanup(log_file);
}

void _initialize_append_reopen_read()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_read(log_file, 96);
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	TEST_ASSERT_TRUE(lempty(log));
	lclose(log);

	cleanup(log_file);
}

void _append_within_first_block()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	int rcount = 5;
	uint8_t payload[80];
	for (int i = 0; i < rcount; i++) lappend_record(&log, payload, sizeof payload);
	lclose(log);

	log = lopen_append(log_file, 96);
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

	struct Log log = lopen_append(log_file, 96);
	constexpr int plen = 69;
	constexpr int rcount = 5;
	constexpr int data_size = rcount * (RHEADER_SIZE + plen);
	ASSERTF(data_size < BSIZE, "test data %d bytes must fit in a block of %d",
			data_size, BSIZE);
	for (int i = 0; i < rcount; i++) {
		uint8_t payload[plen];
		memset(payload, 0xF0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file, 96);
	int n = 0;
	struct RecordHeader rheader;
	uint8_t payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);
	TEST_ASSERT_FALSE(log.read_mode);

	lclose(log);

	cleanup(log_file);
}

void _append_split_header()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	constexpr int plen = 388;
	constexpr int rcount = 10;
	for (int i = 0; i < rcount; i++) {
		uint8_t payload[plen];
		memset(payload, 0xA0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	constexpr int existing_bytes = (RHEADER_SIZE + plen) * rcount;
	// the header of the next appended record is split across blocks
	ASSERTF(existing_bytes < BSIZE, "existing records %d bytes, block %d",
			existing_bytes, BSIZE);
	ASSERTF(existing_bytes + RHEADER_SIZE > BSIZE,
			"next header must straddle the block: existing %d + header %zu <= %d",
			existing_bytes, RHEADER_SIZE, BSIZE);

	uint8_t new_record[] = { 0xde, 0xad, 0xbe, 0xef };
	lappend_record(&log, new_record, sizeof new_record);
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file, 96);
	struct RecordHeader rheader;
	uint8_t payload[4096];
	int n = 0;
	while (lread_record(&log, &rheader, payload) != -1) {
		n++;
		if (n == rcount + 1) {
			TEST_ASSERT_EQUAL_MEMORY(payload, new_record, rheader.plen);
		}
	}
	// the newly appended record is readable
	TEST_ASSERT_EQUAL(rcount + 1, n);

	lclose(log);

	cleanup(log_file);
}

void _append_split_payload()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	constexpr int plen = 512;
	constexpr int rcount = 8;
	constexpr int data_size = rcount * (RHEADER_SIZE + plen);
	// payload is split across blocks
	ASSERTF(data_size - plen < BSIZE, "data %d bytes minus last payload %d "
			"must fit in a block of %d", data_size, plen, BSIZE);
	ASSERTF(data_size > BSIZE, "data %d bytes must exceed a block of %d",
			data_size, BSIZE);
	for (int i = 0; i < rcount; i++) {
		uint8_t payload[plen];
		memset(payload, 0xE0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file, 96);
	int n = 0;
	struct RecordHeader rheader;
	uint8_t payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	lclose(log);

	cleanup(log_file);
}

void _append_multiblock_payload()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	const int nblocks = 10; // 9 data blocks
	constexpr int plen = 8800; // more than two blocks
	constexpr int rcount = 3;
	constexpr int data_size = rcount * (RHEADER_SIZE + plen);
	ASSERTF(data_size < BSIZE * nblocks, "test data %d bytes exceeds %d blocks",
			data_size, nblocks);
	for (int i = 0; i < rcount; i++) {
		uint8_t payload[plen];
		memset(payload, 0xC0 + i, sizeof payload);
		lappend_record(&log, payload, sizeof payload);
	}
	lfsync(log);
	lfsync(log);
	close(log.fd);
	free(log.buf);

	log = lopen_read(log_file, 96);
	int n = 0;
	struct RecordHeader rheader;
	uint8_t payload[plen];
	while (lread_record(&log, &rheader, payload) != -1)
		n++;
	TEST_ASSERT_EQUAL(rcount, n);

	lclose(log);

	cleanup(log_file);
}

void _fsync_mid_read()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file, 96);

	uint8_t buf[6000]; // a large record that spills into the second block
	lappend_record(&log, buf, sizeof(buf));

	// rewind back to the beginning without reading the record
	printf("rewinding\n");
	lrewind(&log, log.header.soffset);

	lfsync(log);

	// rewind back
	lrewind(&log, log.header.soffset);

	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(0, lread_record(&log, &rheader, buf));

	lclose(log);

	cleanup(log_file);
}

void _close_mid_read()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file, 96);

	uint8_t buf[6000]; // a large record that spills into the second block
	lappend_record(&log, buf, sizeof(buf));

	// rewind back to the beginning without reading the record
	lrewind(&log, log.header.soffset);

	lclose(log);

	// reopen at the beginning
	log = lopen_read(log_file, 96);

	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(0, lread_record(&log, &rheader, buf));

	lclose(log);

	cleanup(log_file);
}

void _rewind_within_block()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file, 96);

	// append records within block
	uint8_t buf[256];
	lappend_record(&log, buf, sizeof(buf));
	lappend_record(&log, buf, sizeof(buf));
	lappend_record(&log, buf, sizeof(buf));

	lrewind(&log, log.header.soffset);
	lclose(log);

	log = lopen_read(log_file, 96);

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
	struct Log log = lopen_append(log_file, 96);

	// append a record that fits the block exactly
	uint8_t buf[BSIZE - RHEADER_SIZE];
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
	struct Log log = lopen_append(log_file, 96);

	uint8_t buf[80];
	lappend_record(&log, buf, sizeof(buf));
	lclose(log);

	overwrite(log_file, buf, RHEADER_SIZE, log.header.soffset);

	log = lopen_read(log_file, 96);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-3, lread_record(&log, &rheader, buf));
	TEST_ASSERT_EQUAL(false, log.recovered);

	lclose(log);

	cleanup(log_file);
}

void _corrupted_payload()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file, 96);

	uint8_t buf[80];
	for (uint8_t i = 0; i < sizeof(buf); i++) buf[i] = i;
	lappend_record(&log, buf, sizeof(buf));
	lclose(log);

	// override the payload bytes 0..10 with bytes 20..30
	overwrite(log_file, buf + 20, 10, log.header.soffset + RHEADER_SIZE);

	log = lopen_read(log_file, 96);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-3, lread_record(&log, &rheader, buf));
	TEST_ASSERT_EQUAL(false, log.recovered);

	lclose(log);

	cleanup(log_file);
}

static int expect_lopen_exit(char *path, bool append, uint64_t blocks)
{
	fflush(stdout);
	fflush(stderr);
	pid_t pid = fork();
	TEST_ASSERT_NOT_EQUAL(-1, pid);
	if (pid == 0) {
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull != -1) {
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}
		if (append)
			lopen_append(path, blocks);
		else
			lopen_read(path, blocks);
		_exit(0);
	}
	int status;
	TEST_ASSERT_EQUAL(pid, waitpid(pid, &status, 0));
	TEST_ASSERT_TRUE(WIFEXITED(status));
	return WEXITSTATUS(status);
}

void _open_file_uses_requested_blocks()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 12);
	TEST_ASSERT_EQUAL_UINT64(12, log.header.blocks);
	struct stat sb;
	TEST_ASSERT_EQUAL(0, fstat(log.fd, &sb));
	TEST_ASSERT_EQUAL(12 * BSIZE, sb.st_size);
	lclose(log);

	log = lopen_read(log_file, 12);
	TEST_ASSERT_EQUAL_UINT64(12, log.header.blocks);
	lclose(log);

	cleanup(log_file);
}

void _open_blockdev_does_not_create_file()
{
	char *log_file = test_file(__func__);

	TEST_ASSERT_NOT_EQUAL(0, expect_lopen_exit(log_file, /*append*/false, 0));
	TEST_ASSERT_EQUAL(-1, access(log_file, F_OK));
	TEST_ASSERT_EQUAL(ENOENT, errno);

	TEST_ASSERT_NOT_EQUAL(0, expect_lopen_exit(log_file, /*append*/true, 0));
	TEST_ASSERT_EQUAL(-1, access(log_file, F_OK));
	TEST_ASSERT_EQUAL(ENOENT, errno);

	free(log_file);
}

void _open_blockdev_rejects_regular_file()
{
	char *log_file = test_file(__func__);

	struct Log log = lopen_append(log_file, 96);
	lclose(log);

	TEST_ASSERT_NOT_EQUAL(0, expect_lopen_exit(log_file, /*append*/false, 0));
	TEST_ASSERT_NOT_EQUAL(0, expect_lopen_exit(log_file, /*append*/true, 0));

	cleanup(log_file);
}

int main()
{
	// keep the results if a sanitizer aborts while stdout is redirected
	setvbuf(stdout, NULL, _IOLBF, 0);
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
	RUN_TEST(_open_file_uses_requested_blocks);
	RUN_TEST(_open_blockdev_does_not_create_file);
	RUN_TEST(_open_blockdev_rejects_regular_file);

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

void overwrite(char *log_file, const void *buf, size_t count, uint64_t offset) {
	int fd = open(log_file, O_RDWR);
	if (fd == -1) {
		perror("open");
		TEST_FAIL_MESSAGE("failed to reopen log file");
	}

	// override record header the prefix of its payload
	if (pwrite(fd, buf, count, (off_t) offset) == -1) {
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
