#include "stanza_parser.h"

#include <expat.h>
#include <stdlib.h>
#include <string.h>

#define SP_NS_SEP '\xFF'

typedef struct sp_arena_block {
    struct sp_arena_block *next;
    size_t used, cap;
    unsigned char data[];
} sp_arena_block;

struct sp_parser {
    XML_Parser xp;
    sp_event_fn cb;
    void *userdata;
    int depth;
    int fatal;
    sp_arena_block *arena;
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

static void on_start(void *ud, const XML_Char *name, const XML_Char **atts) {
    sp_parser *p = ud;
    p->depth++;
    if (p->depth != 1) return;

    size_t ns_len;
    const char *local = split_name(name, &ns_len);
    size_t count = 0;
    while (atts[count * 2]) count++;

    sp_node *root = arena_alloc(p, sizeof *root);
    sp_attr *attrs = count ? arena_alloc(p, count * sizeof *attrs) : NULL;
    int ok = root && (count == 0 || attrs);
    if (ok) {
        root->local = dup_str(p, local, strlen(local));
        root->ns = dup_str(p, name, ns_len);
        root->text = dup_str(p, "", 0);
        root->attr_count = count;
        root->attrs = attrs;
        root->child_count = 0;
        root->children = NULL;
        ok = root->local && root->ns && root->text;
    }
    for (size_t i = 0; ok && i < count; i++) {
        const char *attr_name = atts[i * 2];
        size_t attr_ns_len;
        const char *attr_local = split_name(attr_name, &attr_ns_len);
        attrs[i].name = dup_str(p, attr_name, strlen(attr_name));
        attrs[i].ns = dup_str(p, attr_name, attr_ns_len);
        attrs[i].local = dup_str(p, attr_local, strlen(attr_local));
        attrs[i].value = dup_str(p, atts[i * 2 + 1], strlen(atts[i * 2 + 1]));
        ok = attrs[i].name && attrs[i].ns && attrs[i].local && attrs[i].value;
    }
    if (!ok) {
        p->fatal = 1;
        arena_reset(p);
        return;
    }

    sp_event ev = { SP_EV_STREAM_OPEN, root, SP_ERR_NONE };
    if (p->cb) p->cb(p->userdata, &ev);
    arena_reset(p);
}

static void on_end(void *ud, const XML_Char *name) {
    (void)name;
    sp_parser *p = ud;
    if (p->depth > 0) p->depth--;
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
    return p;
}

void sp_parser_destroy(sp_parser *p) {
    if (!p) return;
    XML_ParserFree(p->xp);
    arena_free(p);
    free(p);
}

sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len) {
    if (!p || p->fatal) return SP_FEED_FATAL;
    XML_Parse(p->xp, (const char *)data, (int)len, 0);
    return p->fatal ? SP_FEED_FATAL : SP_FEED_OK;
}
