#include "stanza_parser.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC_MAX_ATTRS 8
#define REC_MAX_CHILDREN 8

typedef struct {
    sp_event_kind kind;
    int root_null;
    char local[64], ns[128], text[256];
    char attrs[REC_MAX_ATTRS][256];
    size_t attr_count;
    char child_local[REC_MAX_CHILDREN][64];
    char child_text[REC_MAX_CHILDREN][256];
    size_t child_count;
} rec_event;

static rec_event rec[64];
static size_t rec_n;

/* Callback passed to sp_parser_create(): snapshots each event into the
 * global rec[] and returns 0 so delivery continues. Not thread-safe. */
static int record(void *ud, const sp_event *e) {
    (void)ud;
    if (rec_n >= sizeof rec / sizeof rec[0]) return 0;
    rec_event *r = &rec[rec_n++];
    memset(r, 0, sizeof *r);
    r->kind = e->kind;
    r->root_null = (e->root == NULL);
    if (e->root) {
        snprintf(r->local, sizeof r->local, "%s", e->root->local);
        snprintf(r->ns, sizeof r->ns, "%s", e->root->ns);
        snprintf(r->text, sizeof r->text, "%s", e->root->text);
        r->attr_count = e->root->attr_count < REC_MAX_ATTRS ? e->root->attr_count : REC_MAX_ATTRS;
        for (size_t i = 0; i < r->attr_count; i++) {
            snprintf(r->attrs[i], sizeof r->attrs[i], "%s=%s",
                     e->root->attrs[i].local, e->root->attrs[i].value);
        }
        r->child_count = e->root->child_count < REC_MAX_CHILDREN ? e->root->child_count : REC_MAX_CHILDREN;
        for (size_t i = 0; i < r->child_count; i++) {
            snprintf(r->child_local[i], sizeof r->child_local[i], "%s",
                     e->root->children[i].local);
            snprintf(r->child_text[i], sizeof r->child_text[i], "%s",
                     e->root->children[i].text);
        }
    }
    return 0;
}

/* Clears the recorder before a test, leaving event storage allocated. */
static void reset_rec(void) { rec_n = 0; }

/* Feeds one NUL-terminated string as a single chunk (length via strlen). */
static void feed_str(sp_parser *p, const char *s) {
    sp_parser_feed(p, (const unsigned char *)s, strlen(s));
}

/* Returns 1 if the recorded root has an attribute local=value, else 0. */
static int has_attr(const rec_event *r, const char *local, const char *value) {
    char want[256];
    snprintf(want, sizeof want, "%s=%s", local, value);
    for (size_t i = 0; i < r->attr_count; i++) {
        if (strcmp(r->attrs[i], want) == 0) return 1;
    }
    return 0;
}

/* Asserts that exactly n events were recorded and their kinds match want[]. */
static void expect_kinds(const sp_event_kind *want, size_t n) {
    assert(rec_n == n);
    for (size_t i = 0; i < n; i++) assert(rec[i].kind == want[i]);
}

#define HDR "<?xml version='1.0'?>" \
            "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'" \
            " xmlns='jabber:client' to='im.example.com' version='1.0'>"
#define HDR_NO_DECL "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'" \
                    " xmlns='jabber:client' to='im.example.com' version='1.0'>"
#define STANZA_XML "<message from='romeo@example.net' to='juliet@im.example.com'" \
                   " type='chat' id='m1'><body>Hi &amp; bye</body></message>"
#define H "<?xml version='1.0'?>" \
          "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'" \
          " xmlns='jabber:client' version='1.0'>"
#define H_NO_DECL "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'" \
                  " xmlns='jabber:client' version='1.0'>"
#define TLS_PROCEED "<proceed xmlns='urn:ietf:params:xml:ns:xmpp-tls'/>"
#define AFTER_MESSAGE "<message id='after'><body>ok</body></message>"
#define TWO_MESSAGES "<message id='a'><body>one</body></message>" \
                     "<message id='b'><body>two</body></message>"

/* Feeds header, stanza and closing tag as whole chunks or one byte at a time. */
static void feed_sequence(sp_parser *p, int byte_by_byte) {
    static const char *const parts[] = { HDR, STANZA_XML, "</stream:stream>" };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (byte_by_byte) {
            for (const char *c = parts[i]; *c; c++)
                sp_parser_feed(p, (const unsigned char *)c, 1);
        } else {
            feed_str(p, parts[i]);
        }
    }
}

/* Creates a parser, feeds the standard sequence with the chosen chunking, then
 * destroys it. Recorded events remain in rec[] for assertions. */
static void run_stanza_sequence(int byte_by_byte) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_sequence(p, byte_by_byte);
    sp_parser_destroy(p);
}

/* Checks the STREAM_OPEN tree: local name, namespace and attributes. */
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

/* Checks stanza classification, decoded attributes and child text. */
static void test_stanza_event_and_tree(void) {
    run_stanza_sequence(0);
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA, SP_EV_STREAM_CLOSE };
    expect_kinds(want, 3);

    const rec_event *r = &rec[1];
    assert(strcmp(r->local, "message") == 0);
    assert(strcmp(r->ns, "jabber:client") == 0);
    assert(has_attr(r, "from", "romeo@example.net"));
    assert(has_attr(r, "to", "juliet@im.example.com"));
    assert(has_attr(r, "type", "chat"));
    assert(has_attr(r, "id", "m1"));
    assert(r->child_count == 1);
    assert(strcmp(r->child_local[0], "body") == 0);
    assert(strcmp(r->child_text[0], "Hi & bye") == 0);
}

/* Whole-chunk and byte-at-a-time feeds must produce identical recordings. */
static void test_chunk_boundaries(void) {
    run_stanza_sequence(0);
    static rec_event whole[8];
    assert(rec_n <= sizeof whole / sizeof whole[0]);
    size_t whole_n = rec_n;
    memcpy(whole, rec, whole_n * sizeof rec[0]);

    run_stanza_sequence(1);
    assert(rec_n == whole_n);
    assert(memcmp(rec, whole, rec_n * sizeof rec[0]) == 0);
}

/* A CRLF split across two chunks is normalized to one LF in the text. */
static void test_crlf_split_chunk(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, HDR "<message><body>a\r");
    feed_str(p, "\nb</body></message>");
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA };
    expect_kinds(want, 2);

    const rec_event *r = &rec[1];
    assert(strcmp(r->local, "message") == 0);
    assert(r->child_count == 1);
    assert(strcmp(r->child_local[0], "body") == 0);
    assert(strcmp(r->child_text[0], "a\nb") == 0);
    sp_parser_destroy(p);
}

/* Every non-stanza top-level element is OTHER_TOP with its expanded name. */
static void test_top_level_kinds(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, HDR
             "<stream:features><starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/></stream:features>"
             "<starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/>"
             "<auth xmlns='urn:ietf:params:xml:ns:xmpp-sasl' mechanism='PLAIN'>AGp1bGlldABwYXNz</auth>"
             "<r xmlns='urn:xmpp:sm:3'/>"
             "</stream:stream>");
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_OTHER_TOP, SP_EV_OTHER_TOP,
                                   SP_EV_OTHER_TOP, SP_EV_OTHER_TOP, SP_EV_STREAM_CLOSE };
    expect_kinds(want, sizeof want / sizeof want[0]);

    assert(strcmp(rec[0].local, "stream") == 0);
    assert(strcmp(rec[0].ns, "http://etherx.jabber.org/streams") == 0);
    assert(strcmp(rec[1].local, "features") == 0);
    assert(strcmp(rec[1].ns, "http://etherx.jabber.org/streams") == 0);
    assert(strcmp(rec[2].local, "starttls") == 0);
    assert(strcmp(rec[2].ns, "urn:ietf:params:xml:ns:xmpp-tls") == 0);
    assert(strcmp(rec[3].local, "auth") == 0);
    assert(strcmp(rec[3].ns, "urn:ietf:params:xml:ns:xmpp-sasl") == 0);
    assert(strcmp(rec[4].local, "r") == 0);
    assert(strcmp(rec[4].ns, "urn:xmpp:sm:3") == 0);
    sp_parser_destroy(p);
}

typedef struct {
    sp_event_kind kind[8];
    sp_error error[8];
    size_t n, errors;
} err_rec;

/* Callback recording event kind/error into err_rec and counting ERROR events;
 * returns 0 so delivery continues. */
static int record_error(void *ud, const sp_event *e) {
    err_rec *r = ud;
    if (r->n < sizeof r->kind / sizeof r->kind[0]) {
        r->kind[r->n] = e->kind;
        r->error[r->n] = e->error;
        r->n++;
    }
    if (e->kind == SP_EV_ERROR) r->errors++;
    return 0;
}

/* Feeds HDR + bad, asserting a fatal SP_ERR_RESTRICTED_XML with no later events. */
static void expect_restricted_xml(const char *bad) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    assert(p);
    char input[512];
    int n = snprintf(input, sizeof input, "%s%s", HDR, bad);
    assert(n > 0 && (size_t)n < sizeof input);
    assert(sp_parser_feed(p, (const unsigned char *)input, (size_t)n) == SP_FEED_FATAL);
    assert(r.n == 2);
    assert(r.errors == 1);
    assert(r.kind[1] == SP_EV_ERROR);
    assert(r.error[1] == SP_ERR_RESTRICTED_XML);
    assert(sp_parser_feed(p, (const unsigned char *)"x", 1) == SP_FEED_FATAL);
    assert(r.n == 2);
    assert(r.errors == 1);
    sp_parser_destroy(p);
}

/* Comments are forbidden XML. */
static void test_comment_rejected(void) { expect_restricted_xml("<!--x-->"); }
/* Processing instructions are forbidden XML. */
static void test_pi_rejected(void) { expect_restricted_xml("<?foo bar?>"); }
/* A DOCTYPE declaration is forbidden XML. */
static void test_doctype_rejected(void) { expect_restricted_xml("<!DOCTYPE stream:stream>"); }
/* Entity declarations are forbidden XML. */
static void test_entity_decl_rejected(void) { expect_restricted_xml("<!ENTITY x \"y\">"); }
/* Entity references are forbidden XML. */
static void test_entity_ref_rejected(void) { expect_restricted_xml("&x;"); }
/* A DOCTYPE marker after text is still classified as restricted XML. */
static void test_buried_doctype_rejected(void) { expect_restricted_xml("abc<!DOCTYPE stream:stream>"); }
/* An entity declaration marker after text is still classified as restricted XML. */
static void test_buried_entity_decl_rejected(void) { expect_restricted_xml("abc<!ENTITY x \"y\">"); }

/* A restart marker inside a comment must not restart the stream. */
static void test_comment_restart_marker_rejected(void) {
    expect_restricted_xml("<!--" H_NO_DECL "-->");
}

/* A restart marker inside a PI must not restart the stream. */
static void test_pi_restart_marker_rejected(void) {
    expect_restricted_xml("<?pi " H_NO_DECL "?>");
}

/* A raw marker inside an attribute value is not a stream restart. */
static void test_attr_restart_marker_not_restart(void) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    char input[512];
    int n;
    assert(p);
    n = snprintf(input, sizeof input, "%s%s", HDR, "<message body='<stream:stream'>");
    assert(n > 0 && (size_t)n < sizeof input);
    assert(sp_parser_feed(p, (const unsigned char *)input, (size_t)n) == SP_FEED_FATAL);
    assert(r.n == 2);
    assert(r.errors == 1);
    assert(r.kind[1] == SP_EV_ERROR);
    assert(r.error[1] == SP_ERR_NOT_WELL_FORMED);
    sp_parser_destroy(p);
}

/* The comment restart-marker case split into single-byte feeds behaves the same. */
static void test_comment_restart_marker_byte_by_byte(void) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    char input[512];
    int n;
    sp_feed_result res = SP_FEED_OK;
    assert(p);
    n = snprintf(input, sizeof input, "%s%s", HDR, "<!--" H_NO_DECL "-->");
    assert(n > 0 && (size_t)n < sizeof input);
    for (int i = 0; i < n && res != SP_FEED_FATAL; i++)
        res = sp_parser_feed(p, (const unsigned char *)input + i, 1);
    assert(res == SP_FEED_FATAL);
    assert(r.errors == 1);
    assert(r.kind[r.n - 1] == SP_EV_ERROR);
    assert(r.error[r.n - 1] == SP_ERR_RESTRICTED_XML);
    for (size_t i = 0; i < r.n; i++)
        assert(r.kind[i] != SP_EV_STREAM_REPLACED);
    sp_parser_destroy(p);
}

/* The PI restart-marker case split into single-byte feeds behaves the same. */
static void test_pi_restart_marker_byte_by_byte(void) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    char input[512];
    int n;
    sp_feed_result res = SP_FEED_OK;
    assert(p);
    n = snprintf(input, sizeof input, "%s%s", HDR, "<?pi " H_NO_DECL "?>");
    assert(n > 0 && (size_t)n < sizeof input);
    for (int i = 0; i < n && res != SP_FEED_FATAL; i++)
        res = sp_parser_feed(p, (const unsigned char *)input + i, 1);
    assert(res == SP_FEED_FATAL);
    assert(r.errors == 1);
    assert(r.kind[r.n - 1] == SP_EV_ERROR);
    assert(r.error[r.n - 1] == SP_ERR_RESTRICTED_XML);
    for (size_t i = 0; i < r.n; i++)
        assert(r.kind[i] != SP_EV_STREAM_REPLACED);
    sp_parser_destroy(p);
}

/* Feeds input and asserts FATAL, exactly one ERROR of the wanted kind, and
 * the expected total event count; later feeds must stay FATAL. */
static void expect_error(const char *input, sp_error want, size_t total_events) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    assert(p);
    assert(sp_parser_feed(p, (const unsigned char *)input, strlen(input)) == SP_FEED_FATAL);
    assert(r.n == total_events);
    assert(r.errors == 1);
    assert(r.kind[r.n - 1] == SP_EV_ERROR);
    assert(r.error[r.n - 1] == want);
    assert(sp_parser_feed(p, (const unsigned char *)"x", 1) == SP_FEED_FATAL);
    assert(r.n == total_events);
    assert(r.errors == 1);
    sp_parser_destroy(p);
}

/* A non-UTF-8 XML declaration is rejected. */
static void test_non_utf8_decl(void) {
    expect_error("<?xml version='1.0' encoding='ISO-8859-1'?>" HDR,
                 SP_ERR_UNSUPPORTED_ENCODING, 1);
}

/* Mismatched tags produce SP_ERR_NOT_WELL_FORMED. */
static void test_malformed_xml(void) {
    expect_error(HDR "<message><body></message>", SP_ERR_NOT_WELL_FORMED, 2);
}

/* Only a stream-namespaced stream element may open the stream. */
static void test_invalid_stream_root(void) {
    expect_error("<foo/>", SP_ERR_NOT_WELL_FORMED, 1);
    expect_error("<x:stream xmlns:x='urn:evil'/>", SP_ERR_NOT_WELL_FORMED, 1);
    expect_error("<stream:stream xmlns:stream='urn:evil'/>", SP_ERR_NOT_WELL_FORMED, 1);
}

/* Non-whitespace text directly inside the stream is rejected. */
static void test_stream_level_text(void) {
    expect_error(HDR "junk<message/>", SP_ERR_NOT_WELL_FORMED, 2);
}

/* Whitespace between top-level elements produces no events. */
static void test_inter_stanza_whitespace(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, HDR "  \n\t " STANZA_XML "</stream:stream>");
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA, SP_EV_STREAM_CLOSE };
    expect_kinds(want, sizeof want / sizeof want[0]);
    sp_parser_destroy(p);
}

/* standalone='no' in the XML declaration is tolerated. */
static void test_standalone_no_is_tolerated(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, "<?xml version='1.0' standalone='no'?>" HDR_NO_DECL
                "<message><body>ok</body></message></stream:stream>");
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA, SP_EV_STREAM_CLOSE };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(rec[1].child_count == 1);
    assert(strcmp(rec[1].child_text[0], "ok") == 0);
    sp_parser_destroy(p);
}

/* Classification uses each element's effective namespace, not only its name. */
static void test_namespace_override_classification(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, HDR
             "<message xmlns='urn:example:not-xmpp'><body>x</body></message>"
             "<x xmlns='urn:example:ext'><message xmlns='jabber:client'/></x>"
             "</stream:stream>");
    const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_OTHER_TOP,
                                   SP_EV_OTHER_TOP, SP_EV_STREAM_CLOSE };
    expect_kinds(want, sizeof want / sizeof want[0]);

    assert(strcmp(rec[1].local, "message") == 0);
    assert(strcmp(rec[1].ns, "urn:example:not-xmpp") == 0);
    assert(strcmp(rec[2].local, "x") == 0);
    assert(strcmp(rec[2].ns, "urn:example:ext") == 0);
    assert(rec[2].child_count == 1);
    assert(strcmp(rec[2].child_local[0], "message") == 0);
    sp_parser_destroy(p);
}

/* Whitespace inside element text is preserved. */
static void test_inner_whitespace_retained(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, HDR "<message><body>a b</body></message>");
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(rec[1].child_count == 1);
    assert(strcmp(rec[1].child_text[0], "a b") == 0);
    sp_parser_destroy(p);
}

/* jabber:server message/presence/iq elements are also stanzas. */
static void test_server_stanza_classification(void) {
    static const char *const names[] = { "message", "presence", "iq" };
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, "<?xml version='1.0'?>"
                "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'"
                " xmlns='jabber:server' version='1.0'>");
    char stanza[32];
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        snprintf(stanza, sizeof stanza, "<%s/>", names[i]);
        feed_str(p, stanza);
    }
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA,
                                          SP_EV_STANZA, SP_EV_STANZA };
    expect_kinds(want, sizeof want / sizeof want[0]);
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        assert(strcmp(rec[i + 1].local, names[i]) == 0);
        assert(strcmp(rec[i + 1].ns, "jabber:server") == 0);
    }
    sp_parser_destroy(p);
}

/* Feeds a stream, a top-level element, a restarted header and a stanza,
 * either whole or one byte at a time. */
static void feed_restart(sp_parser *p, int byte_by_byte, int with_decl) {
    char input[1024];
    const char *header2 = with_decl ? H : H_NO_DECL;
    int n = snprintf(input, sizeof input, "%s%s%s%s", H, TLS_PROCEED, header2, AFTER_MESSAGE);
    assert(n > 0 && (size_t)n < sizeof input);
    if (!byte_by_byte) {
        feed_str(p, input);
        return;
    }
    for (size_t i = 0; i < (size_t)n; i++)
        sp_parser_feed(p, (const unsigned char *)&input[i], 1);
}

/* Asserts OPEN, OTHER_TOP, REPLACED, OPEN, STANZA and the restarted text. */
static void expect_restart_events(void) {
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_OTHER_TOP,
                                          SP_EV_STREAM_REPLACED, SP_EV_STREAM_OPEN,
                                          SP_EV_STANZA };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(rec[2].root_null);
    assert(rec[4].child_count == 1);
    assert(strcmp(rec[4].child_text[0], "ok") == 0);
}

/* A restarted header may bring its own XML declaration. */
static void test_restart_with_declaration(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_restart(p, 0, 1);
    expect_restart_events();
    sp_parser_destroy(p);
}

/* A restarted header need not repeat the XML declaration. */
static void test_restart_without_declaration(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_restart(p, 0, 0);
    expect_restart_events();
    sp_parser_destroy(p);
}

/* Restart markers split one byte per feed are still recognized. */
static void test_restart_split_at_every_byte(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_restart(p, 1, 1);
    expect_restart_events();
    sp_parser_destroy(p);
}

/* Restart-like markers inside CDATA decode as text, not stream headers. */
static void test_cdata_markers_are_text(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, H "<message><body><![CDATA[<stream:stream <?xml version='1.0'?>]]>"
                  "</body></message>");
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(rec[1].child_count == 1);
    assert(strcmp(rec[1].child_text[0], "<stream:stream <?xml version='1.0'?>") == 0);
    sp_parser_destroy(p);
}

/* A clean close followed by a header opens a new stream without REPLACED. */
static void test_clean_close(void) {
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, H "</stream:stream>" H);
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STREAM_CLOSE,
                                          SP_EV_STREAM_OPEN };
    expect_kinds(want, sizeof want / sizeof want[0]);
    sp_parser_destroy(p);
}

/* Nesting deeper than SP_MAX_DEPTH hits SP_ERR_RESOURCE_LIMIT. */
static void test_depth_limit(void) {
    char input[1024];
    char *w = input;
    memcpy(w, HDR, sizeof HDR - 1);
    w += sizeof HDR - 1;
    for (int i = 0; i < 65; i++) {
        memcpy(w, "<x>", 3);
        w += 3;
    }
    for (int i = 0; i < 65; i++) {
        memcpy(w, "</x>", 4);
        w += 4;
    }
    memcpy(w, "</stream:stream>", 16);
    w[16] = '\0';
    expect_error(input, SP_ERR_RESOURCE_LIMIT, 2);
}

/* Text longer than SP_MAX_TEXT_BYTES hits SP_ERR_RESOURCE_LIMIT. */
static void test_text_limit(void) {
    const size_t prefix = strlen(HDR "<message><body>");
    const size_t n = 1048577;
    const size_t suffix = strlen("</body></message>");
    char *input = malloc(prefix + n + suffix + 1);
    assert(input);
    memcpy(input, HDR "<message><body>", prefix);
    memset(input + prefix, 'a', n);
    memcpy(input + prefix + n, "</body></message>", suffix + 1);
    expect_error(input, SP_ERR_RESOURCE_LIMIT, 2);
    free(input);
}

/* Oversized attributes hit SP_ERR_RESOURCE_LIMIT, with or without an early '>'. */
static void test_attribute_limit(void) {
    static const char root_open[] =
        "<stream:stream xmlns:stream='http://etherx.jabber.org/streams'"
        " xmlns='jabber:client' a='";
    const size_t prefix = sizeof root_open - 1;
    const size_t n = SP_MAX_TEXT_BYTES + 1;
    char *input = malloc(prefix + n + 3);
    assert(input);
    for (int with_quote_gt = 0; with_quote_gt < 2; with_quote_gt++) {
        memcpy(input, root_open, prefix);
        memset(input + prefix, 'a', n);
        if (with_quote_gt) input[prefix] = '>';
        memcpy(input + prefix + n, "'>", 3);
        expect_error(input, SP_ERR_RESOURCE_LIMIT, 1);
    }
    free(input);
}

/* An unterminated comment cannot evade the raw-markup cap by containing '>'. */
static void test_incomplete_markup_limit(void) {
    static const char prefix[] = HDR "<!--";
    const size_t n = SP_MAX_TEXT_BYTES + 2;
    char *input = malloc(sizeof prefix - 1 + n + 1);
    assert(input);
    memcpy(input, prefix, sizeof prefix - 1);
    for (size_t i = 0; i < n; i++)
        input[sizeof prefix - 1 + i] = (i & 1u) ? '>' : '<';
    input[sizeof prefix - 1 + n] = '\0';
    expect_error(input, SP_ERR_RESOURCE_LIMIT, 2);
    free(input);
}

/* A false comment terminator must not disarm the raw-markup cap. */
static void test_comment_false_end_limit(void) {
    static const char prefix[] = HDR "<message><!-->";
    const size_t n = SP_MAX_TEXT_BYTES + 3;
    char *input = malloc(sizeof prefix - 1 + n + 1);
    assert(input);
    memcpy(input, prefix, sizeof prefix - 1);
    size_t pos = 0;
    while (pos + 3 <= n) {
        memcpy(input + sizeof prefix - 1 + pos, "<a>", 3);
        pos += 3;
    }
    while (pos < n) input[sizeof prefix - 1 + pos++] = 'x';
    input[sizeof prefix - 1 + n] = '\0';
    expect_error(input, SP_ERR_RESOURCE_LIMIT, 2);
    free(input);
}

typedef struct { size_t n; } abort_rec;

/* Forwards to record(), then returns 1 for a stanza to abort that feed. */
static int record_abort(void *ud, const sp_event *e) {
    abort_rec *r = ud;
    record(NULL, e);
    r->n++;
    return e->kind == SP_EV_STANZA ? 1 : 0;
}

/* An aborted feed stops at the stanza; the next feed delivers events again. */
static void test_callback_abort(void) {
    abort_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_abort, &r);
    assert(p);
    reset_rec();
    assert(sp_parser_feed(p, (const unsigned char *)HDR TWO_MESSAGES,
                          strlen(HDR TWO_MESSAGES)) == SP_FEED_OK);
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(r.n == 2);

    reset_rec();
    static const char third[] = "<message id='c'><body>three</body></message>";
    assert(sp_parser_feed(p, (const unsigned char *)third, sizeof third - 1) == SP_FEED_OK);
    static const sp_event_kind want_after[] = { SP_EV_STANZA };
    expect_kinds(want_after, sizeof want_after / sizeof want_after[0]);
    assert(r.n == 3);
    assert(strcmp(rec[0].child_text[0], "three") == 0);
    sp_parser_destroy(p);
}

/* Forwards to record(), then returns 1 for SP_EV_STREAM_REPLACED. */
static int record_abort_replaced(void *ud, const sp_event *e) {
    size_t *n = ud;
    record(NULL, e);
    (*n)++;
    return e->kind == SP_EV_STREAM_REPLACED ? 1 : 0;
}

/* Aborting on REPLACED leaves the parser between streams for a clean restart. */
static void test_callback_abort_on_restart(void) {
    size_t n = 0;
    sp_parser *p = sp_parser_create(record_abort_replaced, &n);
    assert(p);
    reset_rec();
    static const char first[] = HDR "<message id='first'><body>one</body></message>";
    assert(sp_parser_feed(p, (const unsigned char *)first, sizeof first - 1) == SP_FEED_OK);
    static const char restart[] = H_NO_DECL "<message id='after'><body>two</body></message>";
    assert(sp_parser_feed(p, (const unsigned char *)restart, sizeof restart - 1) == SP_FEED_OK);
    static const sp_event_kind want[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA,
                                          SP_EV_STREAM_REPLACED };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(n == 3);

    reset_rec();
    static const char fresh[] = "  \n" HDR
        "<message id='next'><body>three</body></message></stream:stream>";
    assert(sp_parser_feed(p, (const unsigned char *)fresh, sizeof fresh - 1) == SP_FEED_OK);
    static const sp_event_kind want_after[] = { SP_EV_STREAM_OPEN, SP_EV_STANZA,
                                                SP_EV_STREAM_CLOSE };
    expect_kinds(want_after, sizeof want_after / sizeof want_after[0]);
    assert(strcmp(rec[1].local, "message") == 0);
    assert(rec[1].child_count == 1);
    assert(strcmp(rec[1].child_text[0], "three") == 0);
    assert(n == 6);
    sp_parser_destroy(p);
}

/* End-to-end multi-restart flow: features, SASL, bind and stanza events. */
static void test_full_fsm_flow(void) {
    static const char input[] =
        HDR
        "<stream:features><starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/></stream:features>"
        "<starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/>"
        H
        "<auth xmlns='urn:ietf:params:xml:ns:xmpp-sasl' mechanism='PLAIN'>AGp1bGlldABwYXNz</auth>"
        "<success xmlns='urn:ietf:params:xml:ns:xmpp-sasl'/>"
        H
        "<iq type='set' id='bind1'><bind xmlns='urn:ietf:params:xml:ns:xmpp-bind'/></iq>"
        STANZA_XML
        "</stream:stream>";
    sp_parser *p = sp_parser_create(record, NULL);
    assert(p);
    reset_rec();
    feed_str(p, input);
    static const sp_event_kind want[] = {
        SP_EV_STREAM_OPEN, SP_EV_OTHER_TOP, SP_EV_OTHER_TOP,
        SP_EV_STREAM_REPLACED, SP_EV_STREAM_OPEN, SP_EV_OTHER_TOP, SP_EV_OTHER_TOP,
        SP_EV_STREAM_REPLACED, SP_EV_STREAM_OPEN, SP_EV_STANZA, SP_EV_STANZA,
        SP_EV_STREAM_CLOSE
    };
    expect_kinds(want, sizeof want / sizeof want[0]);
    assert(strcmp(rec[9].local, "iq") == 0);
    assert(strcmp(rec[10].local, "message") == 0);
    assert(rec[10].child_count == 1);
    assert(strcmp(rec[10].child_local[0], "body") == 0);
    assert(strcmp(rec[10].child_text[0], "Hi & bye") == 0);
    sp_parser_destroy(p);
}

/* A complete element at the exact end of a feed must be delivered before
 * sp_parser_feed() returns, with no trailing input needed to flush it. The
 * entity makes feed_raw flush at ';', leaving a partial token; the following
 * tag-end flush is too small for Expat's deferral heuristic, which is the
 * condition this test pins. */
static void test_complete_event_without_trailing_input(void) {
    static const char *const parts[] = { HDR, "<message id='m&amp;n'/>" };

    for (int bytewise = 0; bytewise <= 1; bytewise++) {
        sp_parser *p = sp_parser_create(record, NULL);
        assert(p);
        reset_rec();

        for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
            if (bytewise) {
                for (const char *c = parts[i]; *c; c++)
                    assert(sp_parser_feed(p, (const unsigned char *)c, 1)
                           == SP_FEED_OK);
            } else {
                feed_str(p, parts[i]);
            }
            if (i == 0) {
                assert(rec_n == 1);
                assert(rec[0].kind == SP_EV_STREAM_OPEN);
            }
        }

        assert(rec_n == 2);
        assert(rec[1].kind == SP_EV_STANZA);
        assert(strcmp(rec[1].local, "message") == 0);
        assert(has_attr(&rec[1], "id", "m&n"));
        sp_parser_destroy(p);
    }
}

typedef struct {
    size_t stanzas, errors, replaced;
} budget_rec;

/* Counts stanza/error/replaced events; returns 0 to continue delivery. */
static int record_budget(void *ud, const sp_event *e) {
    budget_rec *r = ud;
    if (e->kind == SP_EV_STANZA) r->stanzas++;
    else if (e->kind == SP_EV_ERROR) r->errors++;
    else if (e->kind == SP_EV_STREAM_REPLACED) r->replaced++;
    return 0;
}

/* The per-stanza budget resets after each completed top-level element and
 * across a stream restart. Each stanza allocates close to SP_MAX_TEXT_BYTES
 * and stays well under SP_MAX_STANZA_BYTES individually, so the loop's
 * cumulative arena allocations exceed the budget unless arena_reset() clears
 * stanza_bytes. */
static void test_stanza_budget_resets(void) {
    budget_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_budget, &r);
    assert(p);

    size_t val_len = SP_MAX_TEXT_BYTES - 64;
    size_t half = SP_MAX_STANZA_BYTES / 2;
    if (half > 512 && val_len > half - 512) val_len = half - 512;
    assert(val_len > 0);
    size_t count = SP_MAX_STANZA_BYTES / val_len + 2;

    static const char prefix[] = "<message a='";
    static const char suffix[] = "'/>";
    size_t prefix_len = sizeof prefix - 1;
    size_t suffix_len = sizeof suffix - 1;
    size_t stanza_len = prefix_len + val_len + suffix_len;
    char *stanza = malloc(stanza_len + 1);
    assert(stanza);
    memcpy(stanza, prefix, prefix_len);
    memset(stanza + prefix_len, 'x', val_len);
    memcpy(stanza + prefix_len + val_len, suffix, suffix_len + 1);

    feed_str(p, HDR);
    assert(r.errors == 0 && r.stanzas == 0 && r.replaced == 0);
    for (size_t i = 0; i < count; i++) {
        assert(sp_parser_feed(p, (const unsigned char *)stanza, stanza_len)
               == SP_FEED_OK);
        assert(r.errors == 0);
        assert(r.stanzas == i + 1);
    }

    /* Close and reopen the stream, then parse one more large stanza. */
    assert(sp_parser_feed(p, (const unsigned char *)"</stream:stream>", 16)
           == SP_FEED_OK);
    feed_str(p, HDR);
    assert(r.errors == 0);
    assert(sp_parser_feed(p, (const unsigned char *)stanza, stanza_len)
           == SP_FEED_OK);
    assert(r.errors == 0);
    assert(r.stanzas == count + 1);
    assert(r.replaced == 0);
    free(stanza);
    sp_parser_destroy(p);
}

/* Total arena bytes for one depth-2 element tree are capped. */
static void test_total_stanza_budget(void) {
    err_rec r = { 0 };
    sp_parser *p = sp_parser_create(record_error, &r);
    size_t i, max = SP_MAX_STANZA_BYTES / 16 + 64;
    assert(p);
    feed_str(p, HDR);                 /* STREAM_OPEN */
    feed_str(p, STANZA_XML);          /* normal stanza must pass */
    assert(r.n == 2 && r.kind[1] == SP_EV_STANZA && r.errors == 0);

    assert(sp_parser_feed(p, (const unsigned char *)"<message>", 9) == SP_FEED_OK);
    for (i = 0; i < max; i++) {
        if (sp_parser_feed(p, (const unsigned char *)"<a/>", 4) != SP_FEED_OK)
            break;
    }
    assert(i < max);
    assert(i > SP_MAX_STANZA_BYTES / 512); /* trip point is not grossly early */
    assert(r.errors == 1);
    assert(r.kind[r.n - 1] == SP_EV_ERROR);
    assert(r.error[r.n - 1] == SP_ERR_RESOURCE_LIMIT);
    assert(sp_parser_feed(p, (const unsigned char *)"<a/>", 4) == SP_FEED_FATAL);
    sp_parser_destroy(p);
}

/* Runs every test; prints a line and returns 0 when all assertions pass. */
int main(void) {
    test_stream_open_event();
    test_stanza_event_and_tree();
    test_complete_event_without_trailing_input();
    test_chunk_boundaries();
    test_crlf_split_chunk();
    test_top_level_kinds();
    test_namespace_override_classification();
    test_inner_whitespace_retained();
    test_server_stanza_classification();
    test_comment_rejected();
    test_pi_rejected();
    test_doctype_rejected();
    test_entity_decl_rejected();
    test_entity_ref_rejected();
    test_buried_doctype_rejected();
    test_buried_entity_decl_rejected();
    test_comment_restart_marker_rejected();
    test_pi_restart_marker_rejected();
    test_attr_restart_marker_not_restart();
    test_comment_restart_marker_byte_by_byte();
    test_pi_restart_marker_byte_by_byte();
    test_non_utf8_decl();
    test_malformed_xml();
    test_invalid_stream_root();
    test_stream_level_text();
    test_inter_stanza_whitespace();
    test_standalone_no_is_tolerated();
    test_restart_with_declaration();
    test_restart_without_declaration();
    test_restart_split_at_every_byte();
    test_cdata_markers_are_text();
    test_clean_close();
    test_depth_limit();
    test_text_limit();
    test_attribute_limit();
    test_incomplete_markup_limit();
    test_comment_false_end_limit();
    test_callback_abort();
    test_callback_abort_on_restart();
    test_full_fsm_flow();
    test_stanza_budget_resets();
    test_total_stanza_budget();
    printf("all tests passed\n");
    return 0;
}
