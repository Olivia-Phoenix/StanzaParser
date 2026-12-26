#include "stanza_parser.h"

#include <expat.h>
#include <stdlib.h>
#include <string.h>

#define SP_NS_SEP '\xFF'
#define SP_FEED_BUF 8192
#define SP_HOLD_MAX 16

/* The synchronous-event guarantee needs Expat's reparse-deferral control. */
#if XML_MAJOR_VERSION < 2 || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION < 6)
#error "StanzaParser requires Expat 2.6.0 or newer"
#endif

static const char sp_decl_mark[] = "<?xml";
static const char sp_stream_mark[] = "<stream:stream";

#if defined(_MSC_VER)
/* C11 flexible array member; MSVC supports it but warns C4200 under /W4. */
#pragma warning(push)
#pragma warning(disable: 4200)
#endif
typedef struct sp_arena_block {
    struct sp_arena_block *next;
    size_t used, cap;
    unsigned char data[];
} sp_arena_block;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

typedef struct sp_build {
    sp_node node;
    struct sp_build **kids;
    size_t kid_count, kid_cap;
    char *text;
    size_t text_len, text_cap;
} sp_build;

enum sp_tag_kind {
    SP_TAG_NONE,
    SP_TAG_UNKNOWN,
    SP_TAG_ELEMENT,
    SP_TAG_DECL,
    SP_TAG_COMMENT,
    SP_TAG_CDATA,
    SP_TAG_PI,
    SP_TAG_BANG
};

struct sp_parser {
    XML_Parser xp;
    sp_event_fn cb;
    void *userdata;
    int depth;
    int fatal;
    int aborted;
    sp_error error;
    sp_arena_block *arena;
    size_t stanza_bytes; /* arena bytes allocated in the current depth-2 tree */
    sp_build *stack[SP_MAX_DEPTH + 1];
    unsigned char feed_buf[SP_FEED_BUF];
    size_t feed_len;
    size_t tag_bytes; /* raw bytes in the current markup construct */
    size_t tag_bang_len;
    char tag_bang[7]; /* bytes after "<!" while classifying the construct */
    char tag_quote;   /* quote character inside that construct, if any */
    int tag_kind;
    int tag_dash_run;
    int tag_bracket_run;
    int tag_prev_q;
    char hold[SP_HOLD_MAX];
    size_t hold_len;
    int between;         /* no parser until the next non-whitespace byte */
    int awaiting_header; /* restart markers are ignored until STREAM_OPEN */
    int in_cdata;
};

/* Clears all raw-markup tracking for a new stream or construct. */
static void tag_reset(sp_parser *p) {
    p->tag_bytes = 0;
    p->tag_bang_len = 0;
    p->tag_quote = 0;
    p->tag_kind = SP_TAG_NONE;
    p->tag_dash_run = 0;
    p->tag_bracket_run = 0;
    p->tag_prev_q = 0;
}

/* Allocates n bytes from the parser arena, rounded up to 8. Reuses the first
 * block with room or adds a new one (at least 4096 bytes). At depth 2 or
 * deeper, allocations count toward SP_MAX_STANZA_BYTES for the current
 * top-level element tree and fail once the budget is exhausted. Returns NULL
 * on allocation failure or budget exhaustion, which callers map to
 * SP_ERR_RESOURCE_LIMIT. Memory is not zeroed and stays valid until
 * arena_reset() or arena_free(). */
static void *arena_alloc(sp_parser *p, size_t n) {
    n = (n + 7u) & ~(size_t)7u;
    if (p->depth >= 2 && n > SP_MAX_STANZA_BYTES - p->stanza_bytes)
        return NULL;
    for (sp_arena_block *b = p->arena; b; b = b->next) {
        if (b->cap - b->used >= n) {
            void *mem = b->data + b->used;
            b->used += n;
            if (p->depth >= 2) p->stanza_bytes += n;
            return mem;
        }
    }
    size_t cap = n > 4096 ? n : 4096;
    sp_arena_block *b = malloc(sizeof *b + cap);
    if (!b) return NULL;
    b->next = p->arena;
    b->used = n;
    b->cap = cap;
    p->arena = b;
    if (p->depth >= 2) p->stanza_bytes += n;
    return b->data;
}

/* Empties every arena block without freeing it, invalidating all pointers
 * previously returned by arena_alloc(). Also resets the per-stanza budget.
 * Called after each callback and when a partially built tree is abandoned. */
static void arena_reset(sp_parser *p) {
    for (sp_arena_block *b = p->arena; b; b = b->next) b->used = 0;
    p->stanza_bytes = 0;
}

/* Frees every arena block and sets p->arena to NULL; only used by destroy. */
static void arena_free(sp_parser *p) {
    sp_arena_block *b = p->arena;
    while (b) {
        sp_arena_block *next = b->next;
        free(b);
        b = next;
    }
    p->arena = NULL;
}

/* Copies n bytes from s into the arena and NUL-terminates the copy. s must
 * have n readable bytes. Returns the arena pointer, or NULL if out of memory. */
static const char *dup_str(sp_parser *p, const char *s, size_t n) {
    char *d = arena_alloc(p, n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

/* Expat expanded names are "ns\xFFlocal" or just "local" without a namespace.
 * Splits name at that separator, writing the URI length to *ns_len and
 * returning a pointer to the local part. The return value aliases name; it is
 * not arena-owned. name must be NUL-terminated and ns_len must be non-NULL. */
static const char *split_name(const char *name, size_t *ns_len) {
    const char *sep = memchr(name, SP_NS_SEP, strlen(name));
    if (!sep) {
        *ns_len = 0;
        return name;
    }
    *ns_len = (size_t)(sep - name);
    return sep + 1;
}

/* Builds an arena-owned sp_build from an Expat start-element callback. name is
 * an expanded name; atts is a NULL-terminated sequence of name/value pairs.
 * All names and values are copied, text starts as "", and no parent link is
 * made. Returns NULL if any allocation fails (caller resets the arena). */
static sp_build *new_node(sp_parser *p, const XML_Char *name, const XML_Char **atts) {
    sp_build *n = arena_alloc(p, sizeof *n);
    if (!n) return NULL;
    memset(n, 0, sizeof *n);

    size_t ns_len;
    const char *local = split_name(name, &ns_len);
    n->node.local = dup_str(p, local, strlen(local));
    n->node.ns = dup_str(p, name, ns_len);
    n->node.text = "";

    size_t count = 0;
    while (atts[count * 2]) count++;
    sp_attr *attrs = count ? arena_alloc(p, count * sizeof *attrs) : NULL;
    if (!n->node.local || !n->node.ns || (count && !attrs)) return NULL;

    for (size_t i = 0; i < count; i++) {
        const char *attr_name = atts[i * 2];
        size_t attr_ns_len;
        const char *attr_local = split_name(attr_name, &attr_ns_len);
        attrs[i].name = dup_str(p, attr_name, strlen(attr_name));
        attrs[i].ns = dup_str(p, attr_name, attr_ns_len);
        attrs[i].local = dup_str(p, attr_local, strlen(attr_local));
        attrs[i].value = dup_str(p, atts[i * 2 + 1], strlen(atts[i * 2 + 1]));
        if (!attrs[i].name || !attrs[i].ns || !attrs[i].local || !attrs[i].value)
            return NULL;
    }
    n->node.attr_count = count;
    n->node.attrs = attrs;
    return n;
}

/* Appends child to parent's growable kids array in the arena, doubling its
 * capacity from 4 as needed. Both nodes must be arena-owned and outlive this
 * call. Returns 1 on success, 0 if arena_alloc() fails. */
static int add_child(sp_parser *p, sp_build *parent, sp_build *child) {
    if (parent->kid_count == parent->kid_cap) {
        size_t cap = parent->kid_cap ? parent->kid_cap * 2 : 4;
        sp_build **kids = arena_alloc(p, cap * sizeof *kids);
        if (!kids) return 0;
        if (parent->kid_count)
            memcpy(kids, parent->kids, parent->kid_count * sizeof *kids);
        parent->kids = kids;
        parent->kid_cap = cap;
    }
    parent->kids[parent->kid_count++] = child;
    return 1;
}

/* Freezes n's attached children into an arena-owned sp_node array and sets
 * child_count/children, so n->node can be emitted. Returns 1 on success
 * (including when there are no children), 0 if out of memory. */
static int finish_children(sp_parser *p, sp_build *n) {
    if (n->kid_count == 0) return 1;
    sp_node *children = arena_alloc(p, n->kid_count * sizeof *children);
    if (!children) return 0;
    for (size_t i = 0; i < n->kid_count; i++) children[i] = n->kids[i]->node;
    n->node.child_count = n->kid_count;
    n->node.children = children;
    return 1;
}

/* Appends up to SP_MAX_TEXT_BYTES - n->text_len bytes of s to n's text, growing
 * its buffer geometrically and keeping it NUL-terminated. s must have len
 * readable bytes. Excess bytes are silently dropped; callers check the cap
 * first. Returns 1 on success, 0 if out of memory. */
static int append_text(sp_parser *p, sp_build *n, const char *s, size_t len) {
    size_t room = SP_MAX_TEXT_BYTES - n->text_len;
    if (len > room) len = room;
    if (len == 0) return 1;

    size_t need = n->text_len + len + 1;
    if (need > n->text_cap) {
        size_t cap = n->text_cap ? n->text_cap : 64;
        while (cap < need) cap *= 2;
        if (cap > SP_MAX_TEXT_BYTES + 1) cap = SP_MAX_TEXT_BYTES + 1;
        char *buf = arena_alloc(p, cap);
        if (!buf) return 0;
        if (n->text_len)
            memcpy(buf, n->text, n->text_len);
        n->text = buf;
        n->text_cap = cap;
    }
    memcpy(n->text + n->text_len, s, len);
    n->text_len += len;
    n->text[n->text_len] = '\0';
    n->node.text = n->text;
    return 1;
}

/* Delivers one non-error event (root may be NULL) to cb synchronously with
 * userdata, then resets the arena, invalidating root. A nonzero callback
 * result sets p->aborted, which stops delivery for the current feed. */
static void emit(sp_parser *p, sp_event_kind kind, const sp_node *root) {
    sp_event ev = { kind, root, SP_ERR_NONE };
    int rc = p->cb ? p->cb(p->userdata, &ev) : 0;
    arena_reset(p);
    if (rc) p->aborted = 1;
}

/* Delivers a final SP_EV_ERROR carrying p->error and a NULL root, then resets
 * the arena. The callback result is ignored; callers then make the parser
 * fatal. Safe to call when cb is NULL. */
static void emit_error(sp_parser *p) {
    sp_event ev = { SP_EV_ERROR, NULL, p->error };
    if (p->cb) p->cb(p->userdata, &ev);
    arena_reset(p);
}

/* Shared Expat-handler body for forbidden XML constructs. ud must be the
 * sp_parser passed to XML_SetUserData. Sets SP_ERR_RESTRICTED_XML and stops
 * parsing; later handlers become no-ops because the error is already set. */
static void reject_restricted(void *ud) {
    sp_parser *p = ud;
    if (p->fatal || p->aborted || p->error != SP_ERR_NONE) return;
    p->error = SP_ERR_RESTRICTED_XML;
    XML_StopParser(p->xp, XML_FALSE);
}

/* Returns 1 iff encoding is "UTF-8" (case-insensitive, exactly five chars);
 * NULL or any other value returns 0. encoding need not be arena-owned. */
static int is_utf8(const XML_Char *encoding) {
    static const char want[] = "UTF-8";
    if (!encoding || strlen(encoding) != sizeof want - 1) return 0;
    for (size_t i = 0; i < sizeof want - 1; i++) {
        unsigned char c = (unsigned char)encoding[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if (c != (unsigned char)want[i]) return 0;
    }
    return encoding[sizeof want - 1] == '\0';
}

/* Expat XML-declaration handler. version and standalone are ignored (in
 * particular standalone='no' is tolerated). A declared encoding other than
 * UTF-8 sets SP_ERR_UNSUPPORTED_ENCODING and stops parsing. ud is the parser. */
static void on_xml_decl(void *ud, const XML_Char *version,
                        const XML_Char *encoding, int standalone) {
    (void)version;
    (void)standalone;
    sp_parser *p = ud;
    if (p->aborted) return;
    if (encoding && !is_utf8(encoding)) {
        p->error = SP_ERR_UNSUPPORTED_ENCODING;
        XML_StopParser(p->xp, XML_FALSE);
    }
}

/* Expat comment handler: rejects any comment via reject_restricted(). */
static void on_comment(void *ud, const XML_Char *s) {
    (void)s;
    reject_restricted(ud);
}

/* Expat processing-instruction handler: rejects any PI via reject_restricted(). */
static void on_pi(void *ud, const XML_Char *target, const XML_Char *data) {
    (void)target;
    (void)data;
    reject_restricted(ud);
}

/* Expat DOCTYPE handler: rejects any DTD via reject_restricted(). */
static void on_doctype(void *ud, const XML_Char *name, const XML_Char *sysid,
                       const XML_Char *pubid, int has_internal_subset) {
    (void)name;
    (void)sysid;
    (void)pubid;
    (void)has_internal_subset;
    reject_restricted(ud);
}

/* Expat entity-declaration handler: rejects any declaration via
 * reject_restricted(); all declaration arguments are ignored. */
static void on_entity_decl(void *ud, const XML_Char *name, int is_parameter_entity,
                           const XML_Char *value, int value_length, const XML_Char *base,
                           const XML_Char *system_id, const XML_Char *public_id,
                           const XML_Char *notation_name) {
    (void)name;
    (void)is_parameter_entity;
    (void)value;
    (void)value_length;
    (void)base;
    (void)system_id;
    (void)public_id;
    (void)notation_name;
    reject_restricted(ud);
}

/* Expat unparsed-entity-declaration handler: rejects it via reject_restricted(). */
static void on_unparsed_entity_decl(void *ud, const XML_Char *name, const XML_Char *base,
                                    const XML_Char *system_id, const XML_Char *public_id,
                                    const XML_Char *notation_name) {
    (void)name;
    (void)base;
    (void)system_id;
    (void)public_id;
    (void)notation_name;
    reject_restricted(ud);
}

/* Expat external-entity-reference handler. Unlike the other handlers it
 * receives the XML_Parser instead of userdata, so it recovers the parser with
 * XML_GetUserData(). Rejects the reference and returns 0 to block expansion. */
static int on_external_entity_ref(XML_Parser xp, const XML_Char *context,
                                  const XML_Char *base, const XML_Char *system_id,
                                  const XML_Char *public_id) {
    (void)context;
    (void)base;
    (void)system_id;
    (void)public_id;
    reject_restricted(XML_GetUserData(xp));
    return 0;
}

/* Expat skipped-entity handler: rejects any skipped entity via
 * reject_restricted(). */
static void on_skipped_entity(void *ud, const XML_Char *name, int is_parameter_entity) {
    (void)name;
    (void)is_parameter_entity;
    reject_restricted(ud);
}

/* Expat start-element handler. ud is the parser, name the expanded element
 * name, and atts Expat's NULL-terminated name/value pair array. Enforces the
 * depth, stream-root and name/attribute byte caps, then builds the node:
 * depth 1 emits SP_EV_STREAM_OPEN without pushing a frame, depth 2 becomes the
 * current top-level frame, and deeper frames attach to their parent. Failures
 * set an error and stop Expat; allocation failures also reset the arena. */
static void on_start(void *ud, const XML_Char *name, const XML_Char **atts) {
    sp_parser *p = ud;
    if (p->fatal || p->aborted || p->error != SP_ERR_NONE) return;
    p->depth++;
    if (p->depth > SP_MAX_DEPTH) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        return;
    }

    if (p->depth == 1) {
        /* Expat reports expanded names, so the raw prefix cannot be enforced here. */
        static const char stream_ns[] = "http://etherx.jabber.org/streams";
        size_t root_ns_len;
        const char *root_local = split_name(name, &root_ns_len);
        if (root_ns_len != sizeof stream_ns - 1 ||
            memcmp(name, stream_ns, root_ns_len) != 0 || strcmp(root_local, "stream") != 0) {
            if (p->error == SP_ERR_NONE) p->error = SP_ERR_NOT_WELL_FORMED;
            XML_StopParser(p->xp, XML_FALSE);
            return;
        }
    }

    size_t name_bytes = strlen(name);
    for (size_t i = 0; atts[i]; i += 2)
        name_bytes += strlen(atts[i]) + strlen(atts[i + 1]);
    if (name_bytes > SP_MAX_TEXT_BYTES) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        return;
    }

    sp_build *n = new_node(p, name, atts);
    if (!n) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        arena_reset(p);
        return;
    }
    if (p->depth == 1) {
        p->awaiting_header = 0;
        emit(p, SP_EV_STREAM_OPEN, &n->node);
        return;
    }
    if (p->depth > 2 && !add_child(p, p->stack[p->depth - 1], n)) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        arena_reset(p);
        return;
    }
    p->stack[p->depth] = n;
}

/* Returns 1 if n is message, presence or iq in the jabber:client or
 * jabber:server namespace, otherwise 0. Called only for completed depth-2
 * elements; n->ns and n->local must be NUL-terminated. */
static int is_stanza(const sp_node *n) {
    return (strcmp(n->ns, "jabber:client") == 0 || strcmp(n->ns, "jabber:server") == 0) &&
           (strcmp(n->local, "message") == 0 || strcmp(n->local, "presence") == 0 ||
            strcmp(n->local, "iq") == 0);
}

/* Expat end-element handler; name is ignored. Depth 1 emits STREAM_CLOSE;
 * depth 2 materializes children, emits STANZA or OTHER_TOP and pops the frame;
 * greater depths only pop, since children were attached at start-element time.
 * A child-array allocation failure sets SP_ERR_RESOURCE_LIMIT and resets the
 * arena. */
static void on_end(void *ud, const XML_Char *name) {
    (void)name;
    sp_parser *p = ud;
    if (p->fatal || p->aborted || p->error != SP_ERR_NONE) return;
    if (p->depth == 1) {
        p->depth = 0;
        emit(p, SP_EV_STREAM_CLOSE, NULL);
        return;
    }
    if (p->depth < 2) return;

    sp_build *n = p->stack[p->depth];
    if (!finish_children(p, n)) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        arena_reset(p);
        return;
    }
    int depth = p->depth--;
    if (depth == 2)
        emit(p, is_stanza(&n->node) ? SP_EV_STANZA : SP_EV_OTHER_TOP, &n->node);
}

static int xml_space(unsigned char c);

/* Expat character-data handler for s[0..len). At stream level any non-whitespace
 * byte is SP_ERR_NOT_WELL_FORMED; inside an element the text is appended to the
 * current node, with overflow reported as SP_ERR_RESOURCE_LIMIT. Text outside
 * any node frame is ignored. */
static void on_text(void *ud, const XML_Char *s, int len) {
    sp_parser *p = ud;
    if (p->fatal || p->aborted || p->error != SP_ERR_NONE) return;
    if (p->depth == 1) {
        for (int i = 0; i < len; i++) {
            if (xml_space((unsigned char)s[i])) continue;
            if (p->error == SP_ERR_NONE) p->error = SP_ERR_NOT_WELL_FORMED;
            XML_StopParser(p->xp, XML_FALSE);
            return;
        }
        return;
    }
    if (p->depth < 2) return;
    sp_build *n = p->stack[p->depth];
    if (n->text_len + (size_t)len > SP_MAX_TEXT_BYTES) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        return;
    }
    if (!append_text(p, n, s, (size_t)len)) {
        if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
        XML_StopParser(p->xp, XML_FALSE);
        arena_reset(p);
    }
}

/* Expat CDATA start handler: mark the range so restart markers written as
 * CDATA text are not mistaken for a new stream header. ud is the parser. */
static void on_start_cdata(void *ud) { ((sp_parser *)ud)->in_cdata = 1; }
/* Expat CDATA end handler: resume restart-marker scanning. */
static void on_end_cdata(void *ud) { ((sp_parser *)ud)->in_cdata = 0; }

/* Creates a fresh Expat namespace parser (separator 0xFF, fixed UTF-8) for the
 * next stream and wires every handler above to p. Every parser, including
 * restart parsers, gets the same handler set. Also resets per-stream state:
 * between/awaiting_header/in_cdata, depth, feed buffer and tag tracking.
 * Returns 1 on success. If Expat cannot be created, sets SP_ERR_RESOURCE_LIMIT
 * and the fatal flag, emits SP_EV_ERROR and returns 0. The caller must release
 * any previous p->xp first, and must not feed bytes until this succeeds. */
static int init_xp(sp_parser *p) {
    p->xp = XML_ParserCreateNS("UTF-8", SP_NS_SEP);
    if (!p->xp) {
        p->error = SP_ERR_RESOURCE_LIMIT;
        p->fatal = 1;
        emit_error(p);
        return 0;
    }
    XML_SetUserData(p->xp, p);
    XML_SetReturnNSTriplet(p->xp, 0);
    XML_SetElementHandler(p->xp, on_start, on_end);
    XML_SetCharacterDataHandler(p->xp, on_text);
    XML_SetParamEntityParsing(p->xp, XML_PARAM_ENTITY_PARSING_NEVER);
    XML_SetCommentHandler(p->xp, on_comment);
    XML_SetProcessingInstructionHandler(p->xp, on_pi);
    XML_SetStartDoctypeDeclHandler(p->xp, on_doctype);
    XML_SetEntityDeclHandler(p->xp, on_entity_decl);
    XML_SetUnparsedEntityDeclHandler(p->xp, on_unparsed_entity_decl);
    XML_SetExternalEntityRefHandler(p->xp, on_external_entity_ref);
    XML_SetSkippedEntityHandler(p->xp, on_skipped_entity);
    XML_SetXmlDeclHandler(p->xp, on_xml_decl);
    XML_SetStartCdataSectionHandler(p->xp, on_start_cdata);
    XML_SetEndCdataSectionHandler(p->xp, on_end_cdata);
    p->between = 0;
    p->awaiting_header = 1;
    p->in_cdata = 0;
    p->depth = 0;
    p->feed_len = 0;
    tag_reset(p);
    return 1;
}

/* Public API: full contract in stanza_parser.h. Allocates the parser and
 * stores cb/userdata; the Expat backend is created on the first non-whitespace
 * byte fed. */
sp_parser *sp_parser_create(sp_event_fn cb, void *userdata) {
    sp_parser *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->cb = cb;
    p->userdata = userdata;
    p->between = 1;
    p->awaiting_header = 1;
    return p;
}

/* Public API: full contract in stanza_parser.h. NULL-safe; frees the Expat
 * backend, all arena blocks and the parser itself without callbacks. */
void sp_parser_destroy(sp_parser *p) {
    if (!p) return;
    if (p->xp) XML_ParserFree(p->xp);
    arena_free(p);
    free(p);
}

/* Scans raw bytes s[0..len) for "<!DOCTYPE" or "<!ENTITY" and returns 1 if
 * either appears, else 0; s need not be NUL-terminated. Expat rejects a DTD
 * after the root element before invoking the declaration handlers, so these
 * markers are used to classify such errors as SP_ERR_RESTRICTED_XML. They are
 * matched even inside ordinary text or CDATA. */
static int restricted_decl(const char *s, size_t len) {
    static const char *const marks[] = { "<!DOCTYPE", "<!ENTITY" };
    static const size_t mark_len[] = { 9, 8 };
    for (size_t m = 0; m < sizeof marks / sizeof marks[0]; m++) {
        for (size_t i = 0; i + mark_len[m] <= len; i++) {
            if (memcmp(s + i, marks[m], mark_len[m]) == 0) return 1;
        }
    }
    return 0;
}

/* Interprets the result of parsing chunk[0..len). Expat errors are classified
 * as SP_ERR_RESTRICTED_XML for undefined entities or syntax/invalid-token
 * errors containing DTD markers, otherwise SP_ERR_NOT_WELL_FORMED. An error
 * already set by a handler is reported, with DTD markers upgrading
 * SP_ERR_NOT_WELL_FORMED to SP_ERR_RESTRICTED_XML. Once an error is set,
 * emits SP_EV_ERROR, frees p->xp, marks the parser fatal and clears held bytes.
 * chunk need not be NUL-terminated; p->xp must be the parser that produced
 * status. */
static void check_parse(sp_parser *p, enum XML_Status status,
                        const char *chunk, size_t len) {
    if (status == XML_STATUS_ERROR && p->error == SP_ERR_NONE && !p->aborted) {
        enum XML_Error code = XML_GetErrorCode(p->xp);
        if (code == XML_ERROR_UNDEFINED_ENTITY ||
            ((code == XML_ERROR_SYNTAX || code == XML_ERROR_INVALID_TOKEN) &&
             restricted_decl(chunk, len)))
            p->error = SP_ERR_RESTRICTED_XML;
        else
            p->error = SP_ERR_NOT_WELL_FORMED;
    }
    /* Stream-level text can stop parsing before expat reaches a buried DTD. */
    if (p->error == SP_ERR_NOT_WELL_FORMED && restricted_decl(chunk, len))
        p->error = SP_ERR_RESTRICTED_XML;
    if (p->error == SP_ERR_NONE) return;
    emit_error(p);
    XML_ParserFree(p->xp);
    p->xp = NULL;
    p->fatal = 1;
    p->hold_len = 0;
}

/* Parses the accumulated p->feed_buf as a non-final Expat chunk, then empties
 * it; buffered bytes are simply dropped when the parser is already fatal.
 * Expat may defer input from a non-final parse, so flushing at tag ends, at
 * ';' (entity references) and at a full buffer keeps byte-at-a-time feeds
 * equivalent to whole-chunk feeds. force_reparse disables that deferral while
 * parsing a tag-end flush, so a completed event is delivered before return;
 * partial-token flushes keep deferral enabled to avoid quadratic reparsing.
 * Also called before a stream restart. */
static void flush_feed(sp_parser *p, int force_reparse) {
    if (!p->feed_len) return;
    if (p->fatal) {
        p->feed_len = 0;
        return;
    }
    if (force_reparse && p->xp)
        XML_SetReparseDeferralEnabled(p->xp, XML_FALSE);
    enum XML_Status st = XML_Parse(p->xp, (const char *)p->feed_buf, (int)p->feed_len, 0);
    check_parse(p, st, (const char *)p->feed_buf, p->feed_len);
    if (force_reparse && p->xp) XML_SetReparseDeferralEnabled(p->xp, XML_TRUE);
    p->feed_len = 0;
}

/* Returns 1 for the four XML whitespace bytes (space, tab, CR, LF), else 0. */
static int xml_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Returns 1 iff n > 0 and s[0..n) is a prefix of "<?xml" or "<stream:stream";
 * prefixes longer than a marker do not match. s need not be NUL-terminated. */
static int marker_match(const char *s, size_t n) {
    return n > 0 && s[0] == '<' &&
           ((n <= sizeof sp_decl_mark - 1 && memcmp(s, sp_decl_mark, n) == 0) ||
            (n <= sizeof sp_stream_mark - 1 && memcmp(s, sp_stream_mark, n) == 0));
}

/* Returns the length of the restart marker if s[0..n) is exactly "<?xml" or
 * "<stream:stream", otherwise 0. s need not be NUL-terminated. */
static size_t marker_complete(const char *s, size_t n) {
    if (n == sizeof sp_decl_mark - 1 && memcmp(s, sp_decl_mark, n) == 0) return n;
    if (n == sizeof sp_stream_mark - 1 && memcmp(s, sp_stream_mark, n) == 0) return n;
    return 0;
}

/* Appends s[0..n) to p->feed_buf, flushing at '>', ';' or a full buffer.
 * Tracks the current markup construct so only its true terminator forces a
 * synchronous reparse: unquoted '>' for tags/declarations, '?>' for PIs,
 * '-->' for comments and ']]>' for CDATA. Other '>' bytes and partial-token
 * flushes keep Expat's reparse deferral enabled, preserving its quadratic-work
 * guard. An unterminated construct cannot exceed SP_MAX_TEXT_BYTES. Stops if
 * the parser turns fatal or the callback aborts. Performs no restart-marker
 * scanning; s need not be NUL-terminated. */
static void feed_raw(sp_parser *p, const unsigned char *s, size_t n) {
    static const char cdata_prefix[] = "[CDATA[";
    for (size_t i = 0; i < n && !p->fatal && !p->aborted; i++) {
        unsigned char c = s[i];
        int tag_end = 0;
        int comment_opened = 0;
        if (c == '<' && !p->tag_bytes) {
            p->tag_bytes = 1;
            p->tag_bang_len = 0;
            p->tag_quote = 0;
            p->tag_kind = SP_TAG_UNKNOWN;
            p->tag_dash_run = 0;
            p->tag_bracket_run = 0;
            p->tag_prev_q = 0;
        } else if (p->tag_bytes) {
            /* Expat defers long tags across feeds, so cap raw markup too. */
            if (++p->tag_bytes > SP_MAX_TEXT_BYTES) {
                if (p->error == SP_ERR_NONE) p->error = SP_ERR_RESOURCE_LIMIT;
                check_parse(p, XML_STATUS_OK, (const char *)&c, 1);
                return;
            }
            int bang_started = 0;
            if (p->tag_kind == SP_TAG_UNKNOWN) {
                if (c == '?') p->tag_kind = SP_TAG_PI;
                else if (c == '!') {
                    p->tag_kind = SP_TAG_BANG;
                    bang_started = 1;
                } else {
                    p->tag_kind = SP_TAG_ELEMENT;
                }
            }
            if (p->tag_kind == SP_TAG_BANG && !bang_started) {
                if (p->tag_bang_len < sizeof p->tag_bang)
                    p->tag_bang[p->tag_bang_len++] = (char)c;
                if (p->tag_bang_len == 1 && c == '-') {
                    /* Still waiting for the second '-' of a comment. */
                } else if (p->tag_bang_len == 2 &&
                           p->tag_bang[0] == '-' && p->tag_bang[1] == '-') {
                    p->tag_kind = SP_TAG_COMMENT;
                    p->tag_dash_run = 0;
                    comment_opened = 1;
                } else if (p->tag_bang_len <= sizeof cdata_prefix - 1 &&
                           memcmp(p->tag_bang, cdata_prefix, p->tag_bang_len) == 0) {
                    if (p->tag_bang_len == sizeof cdata_prefix - 1)
                        p->tag_kind = SP_TAG_CDATA;
                } else {
                    p->tag_kind = SP_TAG_DECL;
                }
            }
            switch (p->tag_kind) {
            case SP_TAG_ELEMENT:
            case SP_TAG_DECL:
                if (p->tag_quote) {
                    if (c == (unsigned char)p->tag_quote) p->tag_quote = 0;
                } else if (c == '\'' || c == '"') {
                    p->tag_quote = (char)c;
                } else if (c == '>') {
                    tag_end = 1;
                }
                break;
            case SP_TAG_PI:
                if (c == '>' && p->tag_prev_q) tag_end = 1;
                p->tag_prev_q = (c == '?');
                break;
            case SP_TAG_COMMENT:
                if (comment_opened) break;
                if (c == '>' && p->tag_dash_run >= 2) tag_end = 1;
                else if (c == '-') p->tag_dash_run++;
                else p->tag_dash_run = 0;
                break;
            case SP_TAG_CDATA:
                if (c == '>' && p->tag_bracket_run >= 2) tag_end = 1;
                else if (c == ']') p->tag_bracket_run++;
                else p->tag_bracket_run = 0;
                break;
            default:
                break;
            }
            if (tag_end) {
                p->tag_bytes = 0;
                p->tag_kind = SP_TAG_NONE;
            }
        }
        p->feed_buf[p->feed_len++] = c;
        if (tag_end)
            flush_feed(p, 1);
        else if (c == '>' || c == ';' || p->feed_len == sizeof p->feed_buf)
            flush_feed(p, 0);
    }
}

/* Handles a detected stream restart. marker[0..marker_len) must be a complete
 * marker returned by marker_complete(). Flushes pending bytes, emits
 * SP_EV_STREAM_REPLACED when a stream is open, frees the old Expat parser,
 * clears held bytes and error, and sets between=1. Unless the callback aborted,
 * initializes a fresh backend and feeds the marker into it; on abort it leaves
 * the parser between streams with no backend, so the next feed starts clean. */
static void restart_stream(sp_parser *p, const unsigned char *marker, size_t marker_len) {
    flush_feed(p, 1);
    if (p->fatal || p->aborted) return;
    if (p->depth > 0) emit(p, SP_EV_STREAM_REPLACED, NULL);
    XML_ParserFree(p->xp);
    p->xp = NULL;
    p->between = 1;
    p->hold_len = 0;
    p->error = SP_ERR_NONE;
    if (p->aborted) {
        p->awaiting_header = 1;
        p->depth = 0;
        p->feed_len = 0;
        tag_reset(p);
        p->in_cdata = 0;
        return;
    }
    if (!init_xp(p)) return;
    feed_raw(p, marker, marker_len);
}

/* Public API: full contract in stanza_parser.h. Clears the per-feed abort flag,
 * creates the backend lazily after inter-stream whitespace, accumulates
 * possible restart markers in p->hold while scanning is allowed (disabled
 * inside an open markup construct (`tag_bytes != 0`), in CDATA, before the
 * first header and deeper than the stream), and sends all
 * other bytes through feed_raw(). Stops on fatal or abort; only fatal maps to
 * SP_FEED_FATAL. */
sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len) {
    if (!p || p->fatal) return SP_FEED_FATAL;
    p->aborted = 0;
    for (size_t i = 0; i < len && !p->fatal && !p->aborted; i++) {
        unsigned char c = data[i];
        if (p->between) {
            if (xml_space(c)) continue;
            if (!init_xp(p)) break;
        }
        int scan = p->tag_bytes == 0 && !p->in_cdata && !p->awaiting_header && p->depth <= 1;
        if (p->hold_len) {
            if (!scan) {
                feed_raw(p, (const unsigned char *)p->hold, p->hold_len);
                p->hold_len = 0;
                if (p->fatal || p->aborted) break;
            } else {
                char next[SP_HOLD_MAX + 1];
                memcpy(next, p->hold, p->hold_len);
                next[p->hold_len] = (char)c;
                size_t n = p->hold_len + 1;
                size_t complete = marker_complete(next, n);
                if (complete) {
                    restart_stream(p, (const unsigned char *)next, complete);
                    continue;
                }
                if (n < SP_HOLD_MAX && marker_match(next, n)) {
                    memcpy(p->hold, next, n);
                    p->hold_len = n;
                    continue;
                }
                feed_raw(p, (const unsigned char *)p->hold, p->hold_len);
                p->hold_len = 0;
                if (p->fatal || p->aborted) break;
            }
        }
        if (scan && c == '<') {
            p->hold[0] = (char)c;
            p->hold_len = 1;
            continue;
        }
        feed_raw(p, &c, 1);
    }
    return p->fatal ? SP_FEED_FATAL : SP_FEED_OK;
}
