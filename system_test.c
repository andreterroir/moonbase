#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

#include "rwal.h"
#include "unity/unity.h"

// required by unity
void setUp() {}
void tearDown() {}

void _initialize_read_reopen_append()
{
	// TODO whats the replacement for the deprecated function?
	char *path = tmpnam(NULL);

	struct Log log = lopen_read(path);
	TEST_ASSERT_TRUE(lempty(log));
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_append(path);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	unlink(path);
}

void _initialize_append_reopen_read()
{
	char *path = tmpnam(NULL);

	struct Log log = lopen_read(path);
	TEST_ASSERT_TRUE(lempty(log));
	lrewind(&log, log.header.soffset);
	struct RecordHeader rheader;
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	log = lopen_read(path);
	TEST_ASSERT_TRUE(lempty(log));
	TEST_ASSERT_EQUAL(-1, lread_record(&log, &rheader, NULL));
	lclose(log);

	unlink(path);
}

int main()
{
	UNITY_BEGIN();

	// TODO run tests with a file and a block device

	RUN_TEST(_initialize_read_reopen_append);
	RUN_TEST(_initialize_append_reopen_read);

	return UNITY_END();
}
