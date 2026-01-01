/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Minimal expectation helper of the host tests: EXPECT(condition, printf-style message...) counts a
 * failure and prints the test file, line and message when the condition is false. expect_summary()
 * prints the verdict line and gives the exit status.
 */
#ifndef SILMA_TESTS_HOST_EXPECT_H
#define SILMA_TESTS_HOST_EXPECT_H

#include <stdarg.h>
#include <stdio.h>

static int expect_failures;

__attribute__((format(printf, 4, 5))) static void expect_at(int ok, const char *file, int line,
							    const char *fmt, ...)
{
	va_list ap;

	if (ok)
		return;
	expect_failures++;
	fprintf(stdout, "%s:%d: expectation failed: ", file, line);
	va_start(ap, fmt);
	vfprintf(stdout, fmt, ap);
	va_end(ap);
	fputc('\n', stdout);
}

#define EXPECT(cond, ...) expect_at((cond) ? 1 : 0, __FILE__, __LINE__, __VA_ARGS__)

static int expect_summary(const char *name)
{
	printf("%s: %s (%d failures)\n", expect_failures ? "FAIL" : "PASS", name, expect_failures);
	return expect_failures ? 1 : 0;
}

#endif /* SILMA_TESTS_HOST_EXPECT_H */
