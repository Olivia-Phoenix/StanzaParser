#ifndef STANZA_PARSER_H
#define STANZA_PARSER_H

#include <stddef.h>

/*
 * Enforced caps: element nesting depth, bytes for text or a name/attribute set,
 * and total arena bytes for the current depth-2 element tree (rounded up to
 * 8-byte arena allocations; reset between completed top-level elements).
 */
#ifndef SP_MAX_DEPTH
#define SP_MAX_DEPTH 64
#endif
#ifndef SP_MAX_TEXT_BYTES
#define SP_MAX_TEXT_BYTES 1048576
#endif
#ifndef SP_MAX_STANZA_BYTES
#define SP_MAX_STANZA_BYTES (4 * SP_MAX_TEXT_BYTES)
#endif

/*
 * Incremental, callback-driven parser for XMPP XML streams.
 *
 * Feed arbitrary TCP chunks to sp_parser_feed(); chunk boundaries need not
 * align with XML constructs. Each completed top-level element is decoded into
 * an sp_node tree and reported through the callback passed to
 * sp_parser_create(). Input is UTF-8 only; comments, processing instructions,
 * DTDs, entities and non-UTF-8 declarations are rejected. A new "<?xml" or
 * "<stream:stream" prefix after an open or closed stream starts a new stream
 * and is reported as SP_EV_STREAM_REPLACED.
 *
 * Typical use:
 *     sp_parser *p = sp_parser_create(cb, userdata);
 *     while (got_bytes) sp_parser_feed(p, buf, n);
 *     sp_parser_destroy(p);
 *
 * One parser serves one connection; calls on a given parser must be serialized.
 * sp_parser_feed() copies or consumes all input during the call. Event pointers
 * are owned by the parser and are valid only inside the callback.
 */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Events delivered to sp_event_fn, in the order they occur. Elements are
 * reported only when complete; root is NULL for the non-element events.
 */
typedef enum {
    SP_EV_STREAM_OPEN,     /* root = <stream:stream> element with its attributes */
    SP_EV_STREAM_CLOSE,    /* root = NULL; closing </stream:stream> was seen */
    SP_EV_STREAM_REPLACED, /* root = NULL; a new stream header was detected */
    SP_EV_STANZA,          /* root = message/presence/iq in jabber:client|server */
    SP_EV_OTHER_TOP,       /* root = any other completed top-level element */
    SP_EV_ERROR            /* root = NULL; error says why, parser is now fatal */
} sp_event_kind;

/* Reason carried by an SP_EV_ERROR event; SP_ERR_NONE for all other events. */
typedef enum {
    SP_ERR_NONE,
    SP_ERR_NOT_WELL_FORMED,      /* XML syntax, wrong stream root, or stream-level text */
    SP_ERR_RESTRICTED_XML,       /* comment, PI, DTD, entity declaration or reference */
    SP_ERR_UNSUPPORTED_ENCODING, /* XML declaration names an encoding other than UTF-8 */
    SP_ERR_RESOURCE_LIMIT        /* depth/byte caps exceeded or allocation failed */
} sp_error;

/* Result of a feed: OK means keep feeding, FATAL means the parser is unusable. */
typedef enum { SP_FEED_OK, SP_FEED_FATAL } sp_feed_result;

/*
 * One attribute. name is the raw expanded "namespace\xFFlocal" string;
 * ns (possibly empty) and local are the split-out parts; value has XML
 * entities expanded. All strings are NUL-terminated and arena-owned.
 */
typedef struct sp_attr { const char *name, *ns, *local, *value; } sp_attr;

/*
 * A decoded element. text is the concatenation of this element's own character
 * data (entities expanded, line endings normalized), not its descendants';
 * it is "" when there is none. attrs/children are arrays of attr_count/
 * child_count entries. Every pointer is arena-owned and expires when the
 * callback returns.
 */
typedef struct sp_node {
    const char *local, *ns, *text;
    size_t attr_count;
    const struct sp_attr *attrs;
    size_t child_count;
    const struct sp_node *children;
} sp_node;

/* An event. error is meaningful only for SP_EV_ERROR; root is NULL when absent. */
typedef struct { sp_event_kind kind; const sp_node *root; sp_error error; } sp_event;

/*
 * Event callback, invoked synchronously from sp_parser_feed() with the
 * userdata given to sp_parser_create(). Return 0 to keep delivering events
 * from the current chunk, nonzero to stop delivery for that chunk only.
 * Do not retain event pointers or destroy the parser from inside the callback.
 */
typedef int (*sp_event_fn)(void *userdata, const sp_event *event);

typedef struct sp_parser sp_parser;

/*
 * Creates a parser for one connection.
 *
 * cb:       event callback; may be NULL, in which case events are discarded.
 * userdata: opaque value passed to cb unchanged; may be NULL.
 * Returns a parser owned by the caller, or NULL if allocation fails. The
 * Expat backend is created lazily on the first non-whitespace byte fed, so
 * create never calls cb. Pair with sp_parser_destroy().
 */
sp_parser *sp_parser_create(sp_event_fn cb, void *userdata);

/*
 * Frees the parser, its Expat backend (if any) and all arena memory. Safe with
 * p == NULL. Makes no callback. Must not be called from inside the callback
 * or concurrently with sp_parser_feed() on the same parser.
 */
void sp_parser_destroy(sp_parser *p);

/*
 * Consumes one chunk of stream bytes. Chunk boundaries may split any XML
 * construct; len may be 0.
 *
 * p:    parser from sp_parser_create(); NULL is tolerated and returns FATAL.
 * data: bytes to consume, with explicit length (NUL bytes are ordinary data).
 *       Only required to stay valid for the duration of this call; must be
 *       UTF-8 XMPP XML.
 * len:  number of bytes in data.
 * Returns SP_FEED_OK if more input can be accepted, SP_FEED_FATAL if p is
 * NULL or has already failed fatally; every later feed also returns FATAL.
 * Events, including SP_EV_ERROR, are delivered synchronously through cb before
 * this function returns, and their pointers expire when cb returns. A callback
 * returning nonzero stops delivery for the current chunk only; the next feed
 * resumes normal delivery. Not thread-safe for the same parser.
 */
sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
