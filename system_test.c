#include <stdlib.h>
#include <stdio.h>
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

void _fsync_mid_read()
{
	char *log_file = test_file(__func__);
	struct Log log = lopen_append(log_file);

	char buf[6000]; // a large record that spills into the second block
	lappend_record(&log, buf, sizeof(buf));

	// rewind back to the beginning without reading the record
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

int main()
{
	UNITY_BEGIN();
	if (mkdtemp(test_dir) == NULL) {
		perror("mkdtemp");
		exit(1);
	}

	// TODO run tests with a file and a block device

	RUN_TEST(_initialize_read_reopen_append);
	RUN_TEST(_initialize_append_reopen_read);
	RUN_TEST(_fsync_mid_read);
	RUN_TEST(_close_mid_read);
	RUN_TEST(_rewind_within_block);
	RUN_TEST(_rewind_to_new_block);

	TEST_ASSERT_MESSAGE(rmdir(test_dir) == 0, test_dir);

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
