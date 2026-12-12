#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

#include "rwal.h"
#include "unity/unity.h"

// required by unity
void setUp() {}
void tearDown() {}

void _open_read_initializes()
{
	// TODO whats the replacement for the deprecated function?
	char *path = tmpnam(NULL);

	struct Log log = lopen_read(path);
	TEST_ASSERT_TRUE(lempty(log));
	lclose(log);

	unlink(path);
}

void _open_append_initializes()
{
	char *path = tmpnam(NULL);

	struct Log log = lopen_read(path);
	TEST_ASSERT_TRUE(lempty(log));
	lclose(log);

	unlink(path);
}

int main()
{
	UNITY_BEGIN();

	// TODO run tests with a file and a block device

	RUN_TEST(_open_read_initializes);
	RUN_TEST(_open_append_initializes);
	// RUN_TEST(_open_read_preserves_empty);
	// RUN_TEST(_open_append_preserves_empty);

	return UNITY_END();
}
