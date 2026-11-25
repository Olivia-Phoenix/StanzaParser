#include "stanza_parser.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    sp_event_kind kind;
    char local[64], ns[128], text[256];
    char attrs[8][256];
    size_t attr_count;
} rec_event;

static rec_event rec[64];
static size_t rec_n;

static int record(void *ud, const sp_event *e) {
    (void)ud;
    if (rec_n >= sizeof rec / sizeof rec[0]) return 0;
    rec_event *r = &rec[rec_n++];
    memset(r, 0, sizeof *r);
    r->kind = e->kind;
    if (e->root) {
        snprintf(r->local, sizeof r->local, "%s", e->root->local);
        snprintf(r->ns, sizeof r->ns, "%s", e->root->ns);
        snprintf(r->text, sizeof r->text, "%s", e->root->text);
        r->attr_count = e->root->attr_count < 8 ? e->root->attr_count : 8;
        for (size_t i = 0; i < r->attr_count; i++) {
            snprintf(r->attrs[i], sizeof r->attrs[i], "%s=%s",
                     e->root->attrs[i].local, e->root->attrs[i].value);
        }
    }
    return 0;
}

static void reset_rec(void) { rec_n = 0; }

static void feed_str(sp_parser *p, const char *s) {
    sp_parser_feed(p, (const unsigned char *)s, strlen(s));
}

static int has_attr(const rec_event *r, const char *local, const char *value) {
    char want[256];
    snprintf(want, sizeof want, "%s=%s", local, value);
    for (size_t i = 0; i < r->attr_count; i++) {
        if (strcmp(r->attrs[i], want) == 0) return 1;
    }
    return 0;
}

static void expect_kinds(const sp_event_kind *want, size_t n) {
    assert(rec_n == n);
    for (size_t i = 0; i < n; i++) assert(rec[i].kind == want[i]);
}

static void test_stream_open_event(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, "<?xml version='1.0'?>"
                "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'"
                " xmlns='jabber:client' to='im.example.com' version='1.0'>");
    assert(rec_n == 1);
    assert(rec[0].kind == SP_EV_STREAM_OPEN);
    assert(strcmp(rec[0].local, "stream") == 0);
    assert(strcmp(rec[0].ns, "http://etherx.jabber.org/streams") == 0);
    assert(has_attr(&rec[0], "to", "im.example.com"));
    sp_parser_destroy(p);
}

int main(void) {
    test_stream_open_event();
    printf("all tests passed\n");
    return 0;
}
