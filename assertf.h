#ifndef assertf_h
#define assertf_h

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(__GNUC__) || defined(__clang__)
#define ASSERTF_ATTRS_ __attribute__((noreturn, cold, format(printf, 5, 6)))
#else
#define ASSERTF_ATTRS_
#endif

static inline ASSERTF_ATTRS_ void assertf_fail(const char *expr,
		const char *file, int line, const char *func, const char *fmt, ...)
{
	fflush(stdout); // keep preceding log output ahead of the diagnostic
	fprintf(stderr, "%s:%d: %s: Assertion `%s' failed: ", file, line, func,
			expr);
	va_list args;
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);
	fputc('\n', stderr);
	abort();
}

#define ASSERTF_CHECK_(cond, expr, ...) ((cond) ? (void) 0 \
		: assertf_fail(expr, __FILE__, __LINE__, __func__, __VA_ARGS__))

// ASSERTF(cond, fmt, ...) aborts with the condition and formatted values when
// cond is false. Under NDEBUG it compiles inside sizeof, so nothing is
// evaluated, yet its variables count as used. CHECKF stays on under NDEBUG.
// More assertions may become CHECKF (enabled in release builds) later.
#ifdef NDEBUG
#define ASSERTF(cond, ...) \
	((void) sizeof(ASSERTF_CHECK_(cond, #cond, __VA_ARGS__), 0))
#else
#define ASSERTF(cond, ...) ASSERTF_CHECK_(cond, #cond, __VA_ARGS__)
#endif

#define CHECKF(cond, ...) ASSERTF_CHECK_(cond, #cond, __VA_ARGS__)

#endif
