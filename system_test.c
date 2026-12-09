#include <stdlib.h>
#include <unistd.h>

#include "rwal.h"
#include "unity/unity.h"

// required by unity
void setUp() {}
void tearDown() {}

void _open_read_initializes()
{
	// TODO move into a function
	char path[] = "/tmp/rwal-systest-XXXXXX";
	int fd = mkstemp(path);
	unlink(path);
	// TODO use aborting assert when the test is broken
	// and not code under test
	TEST_ASSERT_NOT_EQUAL(-1, fd);

	struct Log log = lopen_read(path);

	close(fd);
}

int main()
{
	UNITY_BEGIN();

	// TODO run tests with a file and a block device

	RUN_TEST(_open_read_initializes);
	// RUN_TEST(_open_append_initializes);
	// RUN_TEST(_open_read_preserves_empty);
	// RUN_TEST(_open_append_preserves_empty);

	return UNITY_END();
}
