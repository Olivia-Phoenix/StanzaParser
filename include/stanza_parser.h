#ifndef STANZA_PARSER_H
#define STANZA_PARSER_H

#include <stddef.h>

#define SP_MAX_DEPTH 64
#define SP_MAX_TEXT_BYTES 1048576

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SP_EV_STREAM_OPEN,
    SP_EV_STREAM_CLOSE,
    SP_EV_STREAM_REPLACED,
    SP_EV_STANZA,
    SP_EV_OTHER_TOP,
    SP_EV_ERROR
} sp_event_kind;

typedef enum {
    SP_ERR_NONE,
    SP_ERR_NOT_WELL_FORMED,
    SP_ERR_RESTRICTED_XML,
    SP_ERR_UNSUPPORTED_ENCODING,
    SP_ERR_RESOURCE_LIMIT
} sp_error;

typedef enum { SP_FEED_OK, SP_FEED_FATAL } sp_feed_result;

typedef struct sp_attr { const char *name, *ns, *local, *value; } sp_attr;

typedef struct sp_node {
    const char *local, *ns, *text;
    size_t attr_count;
    const struct sp_attr *attrs;
    size_t child_count;
    const struct sp_node *children;
} sp_node;

typedef struct { sp_event_kind kind; const sp_node *root; sp_error error; } sp_event;

typedef int (*sp_event_fn)(void *userdata, const sp_event *event);

typedef struct sp_parser sp_parser;

/* Event pointers are valid only until the callback returns. */
sp_parser *sp_parser_create(sp_event_fn cb, void *userdata);
void sp_parser_destroy(sp_parser *p);
sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
