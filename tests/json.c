/* unit tests for json.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json.h"

static int failed;

static void
get(const char *src, const char *path, const char *want)
{
	char *buf = strdup(src);
	Block *m;
	const char *got = jstr(jparse(buf, &m), path);
	if (want ? !got || strcmp(got, want) : got != NULL) {
		printf("FAIL %s at %s: got %s, want %s\n", src, path, got ? got : "nothing", want ? want : "nothing");
		failed = 1;
	}
	jfree(m);
	free(buf);
}

static void
bad(const char *src)
{
	char *buf = strdup(src);
	Block *m;
	if (jparse(buf, &m)) {
		printf("FAIL accepted: %.40s\n", src);
		failed = 1;
	}
	jfree(m);
	free(buf);
}

int
main(void)
{
	const char *doc = "{\"a\": {\"b\": [1, {\"c\": \"x\"}, -2.5e3]}, \"t\":true,\"n\":null , \"e\":{}, \"l\":[]}";
	get(doc, "a.b.0", "1");
	get(doc, "a.b.1.c", "x");
	get(doc, "a.b.2", "-2.5e3");
	get(doc, "a.b.3", NULL);
	get(doc, "a.x.c", NULL);
	get(doc, "t", "true");
	get(doc, "n", "null");
	get(doc, "e.x", NULL);
	get(doc, "l.0", NULL);
	get("{\"s\":\"q\\\"\\\\\\/\\n\\t\"}", "s", "q\"\\/\n\t");
	get("{\"s\":\"\\u00e9\\u20ac\\ud83c\\udfb5\"}", "s", "\xc3\xa9\xe2\x82\xac\xf0\x9f\x8e\xb5");
	get("{\"s\":\"\\ud83c!\"}", "s", "\xef\xbf\xbd!");
	bad("");
	bad("{");
	bad("[1,2");
	bad("{\"a\"}");
	bad("{\"a\":\"open");
	bad("[\"\\u12\"]");
	bad("[1 2]");
	bad("[@]");

	/* every truncation of a document must be refused, not crash */
	for (size_t n = 0; n < strlen(doc); n++) {
		char *cut = strdup(doc);
		cut[n] = 0;
		bad(cut);
		free(cut);
	}
	char *deep = malloc(100001);
	memset(deep, '[', 100000);
	deep[100000] = 0;
	bad(deep);
	free(deep);
	if (!failed)
		puts("ok   json");
	return failed;
}
