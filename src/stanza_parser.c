#include "stanza_parser.h"

#include <expat.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SP_NS_SEP '\xFF'
#define SP_MAX_DEPTH 64
#define SP_MAX_TEXT_BYTES 1048576
#define SP_FEED_BUF 8192

typedef struct sp_arena_block {
    struct sp_arena_block *next;
    size_t used, cap;
    unsigned char data[];
} sp_arena_block;

typedef struct sp_build {
    sp_node node;
    struct sp_build **kids;
    size_t kid_count, kid_cap;
    char *text;
    size_t text_len, text_cap;
} sp_build;

struct sp_parser {
    XML_Parser xp;
    sp_event_fn cb;
    void *userdata;
    int depth;
    int fatal;
    int xml_decl_seen;
    sp_error error;
    sp_arena_block *arena;
    sp_build *stack[SP_MAX_DEPTH + 1];
    unsigned char feed_buf[SP_FEED_BUF];
    size_t feed_len;
};

static void *arena_alloc(sp_parser *p, size_t n) {
    n = (n + 7u) & ~(size_t)7u;
    for (sp_arena_block *b = p->arena; b; b = b->next) {
        if (b->cap - b->used >= n) {
            void *mem = b->data + b->used;
            b->used += n;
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
    return b->data;
}

static void arena_reset(sp_parser *p) {
    for (sp_arena_block *b = p->arena; b; b = b->next) b->used = 0;
}

static void arena_free(sp_parser *p) {
    sp_arena_block *b = p->arena;
    while (b) {
        sp_arena_block *next = b->next;
        free(b);
        b = next;
    }
    p->arena = NULL;
}

static const char *dup_str(sp_parser *p, const char *s, size_t n) {
    char *d = arena_alloc(p, n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

/* Expat expanded names are "ns\xFFlocal" or just "local" without a namespace. */
static const char *split_name(const char *name, size_t *ns_len) {
    const char *sep = memchr(name, SP_NS_SEP, strlen(name));
    if (!sep) {
        *ns_len = 0;
        return name;
    }
    *ns_len = (size_t)(sep - name);
    return sep + 1;
}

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

static int add_child(sp_parser *p, sp_build *parent, sp_build *child) {
    if (parent->kid_count == parent->kid_cap) {
        size_t cap = parent->kid_cap ? parent->kid_cap * 2 : 4;
        sp_build **kids = arena_alloc(p, cap * sizeof *kids);
        if (!kids) return 0;
        memcpy(kids, parent->kids, parent->kid_count * sizeof *kids);
        parent->kids = kids;
        parent->kid_cap = cap;
    }
    parent->kids[parent->kid_count++] = child;
    return 1;
}

static int finish_children(sp_parser *p, sp_build *n) {
    if (n->kid_count == 0) return 1;
    sp_node *children = arena_alloc(p, n->kid_count * sizeof *children);
    if (!children) return 0;
    for (size_t i = 0; i < n->kid_count; i++) children[i] = n->kids[i]->node;
    n->node.child_count = n->kid_count;
    n->node.children = children;
    return 1;
}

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

static void emit(sp_parser *p, sp_event_kind kind, const sp_node *root) {
    sp_event ev = { kind, root, SP_ERR_NONE };
    if (p->cb) p->cb(p->userdata, &ev);
    arena_reset(p);
}

static void emit_error(sp_parser *p) {
    sp_event ev = { SP_EV_ERROR, NULL, p->error };
    if (p->cb) p->cb(p->userdata, &ev);
    arena_reset(p);
}

static void reject_restricted(void *ud) {
    sp_parser *p = ud;
    if (p->fatal || p->error != SP_ERR_NONE) return;
    p->error = SP_ERR_RESTRICTED_XML;
    XML_StopParser(p->xp, XML_FALSE);
}

static void on_xml_decl(void *ud, const XML_Char *version,
                        const XML_Char *encoding, int standalone) {
    (void)version;
    (void)standalone;
    sp_parser *p = ud;
    p->xml_decl_seen = 1;
    if (encoding && strcasecmp(encoding, "UTF-8") != 0) {
        p->error = SP_ERR_UNSUPPORTED_ENCODING;
        XML_StopParser(p->xp, XML_FALSE);
    }
}

static void on_comment(void *ud, const XML_Char *s) {
    (void)s;
    reject_restricted(ud);
}

static void on_pi(void *ud, const XML_Char *target, const XML_Char *data) {
    (void)target;
    (void)data;
    reject_restricted(ud);
}

static void on_doctype(void *ud, const XML_Char *name, const XML_Char *sysid,
                       const XML_Char *pubid, int has_internal_subset) {
    (void)name;
    (void)sysid;
    (void)pubid;
    (void)has_internal_subset;
    reject_restricted(ud);
}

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

static void on_skipped_entity(void *ud, const XML_Char *name, int is_parameter_entity) {
    (void)name;
    (void)is_parameter_entity;
    reject_restricted(ud);
}

static void on_start(void *ud, const XML_Char *name, const XML_Char **atts) {
    sp_parser *p = ud;
    if (p->fatal) return;
    p->depth++;
    if (p->depth > SP_MAX_DEPTH) {
        p->fatal = 1;
        return;
    }

    sp_build *n = new_node(p, name, atts);
    if (!n) {
        p->fatal = 1;
        arena_reset(p);
        return;
    }
    if (p->depth == 1) {
        emit(p, SP_EV_STREAM_OPEN, &n->node);
        return;
    }
    if (p->depth > 2 && !add_child(p, p->stack[p->depth - 1], n)) {
        p->fatal = 1;
        arena_reset(p);
        return;
    }
    p->stack[p->depth] = n;
}

static int is_stanza(const sp_node *n) {
    return (strcmp(n->ns, "jabber:client") == 0 || strcmp(n->ns, "jabber:server") == 0) &&
           (strcmp(n->local, "message") == 0 || strcmp(n->local, "presence") == 0 ||
            strcmp(n->local, "iq") == 0);
}

static void on_end(void *ud, const XML_Char *name) {
    (void)name;
    sp_parser *p = ud;
    if (p->fatal) return;
    if (p->depth == 1) {
        p->depth = 0;
        emit(p, SP_EV_STREAM_CLOSE, NULL);
        return;
    }
    if (p->depth < 2) return;

    sp_build *n = p->stack[p->depth];
    if (!finish_children(p, n)) {
        p->fatal = 1;
        arena_reset(p);
        return;
    }
    int depth = p->depth--;
    if (depth == 2)
        emit(p, is_stanza(&n->node) ? SP_EV_STANZA : SP_EV_OTHER_TOP, &n->node);
}

static void on_text(void *ud, const XML_Char *s, int len) {
    sp_parser *p = ud;
    if (p->fatal || p->depth < 2) return;
    if (!append_text(p, p->stack[p->depth], s, (size_t)len)) {
        p->fatal = 1;
        arena_reset(p);
    }
}

sp_parser *sp_parser_create(sp_event_fn cb, void *userdata) {
    sp_parser *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->xp = XML_ParserCreateNS("UTF-8", SP_NS_SEP);
    if (!p->xp) {
        free(p);
        return NULL;
    }
    p->cb = cb;
    p->userdata = userdata;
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
    return p;
}

void sp_parser_destroy(sp_parser *p) {
    if (!p) return;
    if (p->xp) XML_ParserFree(p->xp);
    arena_free(p);
    free(p);
}

/* Expat rejects a DTD declaration after the root element before invoking the
   declaration handlers, so find those markers anywhere in the failing chunk. */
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

static void check_parse(sp_parser *p, enum XML_Status status,
                        const char *chunk, size_t len) {
    if (status == XML_STATUS_ERROR && p->error == SP_ERR_NONE) {
        enum XML_Error code = XML_GetErrorCode(p->xp);
        if (code == XML_ERROR_UNDEFINED_ENTITY ||
            ((code == XML_ERROR_SYNTAX || code == XML_ERROR_INVALID_TOKEN) &&
             restricted_decl(chunk, len)))
            p->error = SP_ERR_RESTRICTED_XML;
        else
            p->error = SP_ERR_NOT_WELL_FORMED;
    }
    if (p->error == SP_ERR_NONE) return;
    emit_error(p);
    XML_ParserFree(p->xp);
    p->xp = NULL;
    p->fatal = 1;
}

/* Expat may defer input from a non-final parse until the next call; flushing
   at tag ends keeps byte-at-a-time feeds equivalent to whole-chunk feeds.
   Entity references end at ';' and are flushed there for the same reason. */
static void flush_feed(sp_parser *p) {
    if (!p->feed_len) return;
    if (p->fatal) {
        p->feed_len = 0;
        return;
    }
    /* shortcut: repeated declarations are dropped without checking their encoding, upgrade when stream-restart handling consumes them before expat. */
    if (p->xml_decl_seen && p->feed_len > 5 && memcmp(p->feed_buf, "<?xml", 5) == 0 &&
        (p->feed_buf[5] == '?' || p->feed_buf[5] == ' ' || p->feed_buf[5] == '\t' ||
         p->feed_buf[5] == '\r' || p->feed_buf[5] == '\n')) {
        p->feed_len = 0;
        return;
    }
    check_parse(p, XML_Parse(p->xp, (const char *)p->feed_buf, (int)p->feed_len, 0),
                (const char *)p->feed_buf, p->feed_len);
    p->feed_len = 0;
}

sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len) {
    if (!p || p->fatal) return SP_FEED_FATAL;
    for (size_t i = 0; i < len; i++) {
        if (p->fatal) break;
        p->feed_buf[p->feed_len++] = data[i];
        if (data[i] == '>' || data[i] == ';' || p->feed_len == sizeof p->feed_buf) flush_feed(p);
    }
    return p->fatal ? SP_FEED_FATAL : SP_FEED_OK;
}
