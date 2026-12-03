/* tap.h — pruebas con salida TAP (Test Anything Protocol), sin framework: `ok N - nombre` por caso y el
 * plan `1..N` al final. Meson las lee con `protocol: 'tap'`. Sólo para las pruebas del extractor. */
#pragma once
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int tap_n, tap_failed;

[[maybe_unused, gnu::format(printf, 2, 3)]] static bool ok(bool cond, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("%s %d - ", cond ? "ok" : "not ok", ++tap_n);
	vprintf(fmt, ap);
	(void)putchar('\n');
	va_end(ap);
	if (!cond)
		tap_failed++;
	(void)fflush(stdout);
	return cond;
}

/* Un diagnóstico (`# ...`): TAP lo muestra pero no lo cuenta. */
[[maybe_unused, gnu::format(printf, 1, 2)]] static void diag(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	(void)fputs("# ", stdout);
	vprintf(fmt, ap);
	(void)putchar('\n');
	va_end(ap);
}

[[maybe_unused]] static bool is_str(const char *got, const char *want, const char *name)
{
	bool c = got && strcmp(got, want) == 0;
	if (!ok(c, "%s", name)) {
		diag("  esperaba: %s", want);
		diag("  obtuvo:   %s", got ? got : "(nullptr)");
	}
	return c;
}

[[maybe_unused]] static bool is_i64(int64_t got, int64_t want, const char *name)
{
	bool c = got == want;
	if (!ok(c, "%s", name))
		diag("  esperaba %" PRId64 ", obtuvo %" PRId64, want, got);
	return c;
}

[[maybe_unused]] static int tap_done(void)
{
	printf("1..%d\n", tap_n);
	return tap_failed ? 1 : 0;
}
