# Stanza Stream Parser Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a C library that turns an incremental XMPP XML byte stream into one structured event per top-level element for an FSM driving TLS/SASL/bind.

**Architecture:** Expat in push mode with namespace processing owns XML well-formedness, UTF-8 and entity expansion. A thin layer rejects XMPP-prohibited constructs, builds a per-event arena tree, classifies depth-1 elements, and detects stream restarts. Event data is valid only during the synchronous callback.

**Tech Stack:** C11, CMake ≥ 3.16, Expat ≥ 2.6.0 (`find_package(EXPAT 2.6.0)`), ctest + assert-based C tests.

**Spec:** `docs/superpowers/specs/2026-11-25-stanza-stream-parser-design.md`

## Global Constraints

- Every value in the spec's Constraints and Decisions sections is binding, in particular: stream namespace URI `http://etherx.jabber.org/streams`; content namespaces `jabber:client` and `jabber:server`; stanza local names `message`, `presence`, `iq`; UTF-8 only; prefix `stream` only.
- Namespace separator passed to `XML_ParserCreateNS` is `\xFF`; names are split on it into `ns` and `local`.
- `SP_MAX_DEPTH` = 64; `SP_MAX_TEXT_BYTES` = 1048576.
- Event pointers are valid only until the event callback returns; the arena is reset after it returns.
- No sockets, TLS, SASL, routing or serialization in this library.
- Test command from the repo root: `cmake -S . -B build`, `cmake --build build`, `ctest --test-dir build --output-on-failure`.

## Review Focus

These are inputs the spec implies that no single happy-path test covers. Each line has a test in the owning task.

1. CDATA containing literal `<stream:stream` or `<?xml` must not trigger a restart — Task 6, `test_cdata_markers_are_text`.
2. A stanza whose default namespace is overridden by a namespace declaration must be classified by the effective namespace, not the spelling — Task 3, `test_namespace_override_classification`.
3. `standalone='no'` in an XML declaration must be tolerated (RFC 6120 §11.5 permits ignoring it) — Task 5, `test_standalone_no_is_tolerated`.
4. A chunk ending between `\r` and `\n` must produce normalized LF text exactly like a single chunk — Task 2, `test_crlf_split_chunk`.
5. A nonzero callback return must stop event delivery without marking the parser fatal — Task 7, `test_callback_abort`.

---

### Task 1: Project scaffold, public API, first stream-open event

**Files:**
- Create: `CMakeLists.txt`, `.gitignore`, `include/stanza_parser.h`, `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Produces: the full public API below, plus the test recorder used by every later task.

```c
typedef enum { SP_EV_STREAM_OPEN, SP_EV_STREAM_CLOSE, SP_EV_STREAM_REPLACED,
               SP_EV_STANZA, SP_EV_OTHER_TOP, SP_EV_ERROR } sp_event_kind;
typedef enum { SP_ERR_NONE, SP_ERR_NOT_WELL_FORMED, SP_ERR_RESTRICTED_XML,
               SP_ERR_UNSUPPORTED_ENCODING, SP_ERR_RESOURCE_LIMIT } sp_error;
typedef enum { SP_FEED_OK, SP_FEED_FATAL } sp_feed_result;

typedef struct { const char *name, *ns, *local, *value; } sp_attr;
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
sp_parser *sp_parser_create(sp_event_fn cb, void *userdata);
void sp_parser_destroy(sp_parser *p);
sp_feed_result sp_parser_feed(sp_parser *p, const unsigned char *data, size_t len);
```

Test harness in `tests/test_stanza_parser.c` (reuse unchanged in later tasks):

```c
typedef struct { sp_event_kind kind; char local[64], ns[128], text[256];
                 char attrs[8][256]; size_t attr_count; } rec_event;
static rec_event rec[64]; static size_t rec_n;
static int record(void *ud, const sp_event *e) { /* copy kind/local/ns/text/attrs with snprintf */ }
static void reset_rec(void) { rec_n = 0; }
static void feed_str(sp_parser *p, const char *s) { sp_parser_feed(p, (const unsigned char *)s, strlen(s)); }
static int has_attr(const rec_event *r, const char *local, const char *value);
static void expect_kinds(const sp_event_kind *want, size_t n);
```

- [ ] **Step 1: Write failing test**

`test_stream_open_event`: feed `<?xml version='1.0'?><stream:stream xmlns:stream='http://etherx.jabber.org/streams' xmlns='jabber:client' to='im.example.com' version='1.0'>`. Assert one event, kind `SP_EV_STREAM_OPEN`, root local `stream`, ns `http://etherx.jabber.org/streams`, `has_attr("to","im.example.com")`.

- [ ] **Step 2: Add build files**

`CMakeLists.txt`: `cmake_minimum_required(VERSION 3.16)`, `project(stanzaparser C)`, `set(CMAKE_C_STANDARD 11)`, `find_package(EXPAT 2.6.0 REQUIRED)`, static library `stanzaparser` from `src/stanza_parser.c` with `include/` public include dir, `enable_testing()`, test executable `test_stanza_parser` linked to `stanzaparser` and `EXPAT::EXPAT`, `add_test(NAME unit COMMAND test_stanza_parser)`. `.gitignore`: `build/`.

- [ ] **Step 3: Run tests to verify failure**

Run from repo root: `cmake -S . -B build`, `cmake --build build`, `ctest --test-dir build --output-on-failure`. Expected: compile failure, missing `include/stanza_parser.h`.

- [ ] **Step 4: Implement scaffold and stream-open event**

Implement exactly the API above in `src/stanza_parser.c`. In `sp_parser_create`, create an expat parser with `XML_ParserCreateNS("UTF-8", '\xFF')`, `XML_SetUserData`, `XML_SetReturnNSTriplet(parser, 0)`. Start/end handlers track depth (root = 1). At the depth-1 start handler, split the expanded name on `\xFF`, build the root node from attributes, invoke the callback with `SP_EV_STREAM_OPEN`, then reset the arena after the callback returns. `sp_parser_feed` calls `XML_Parse(p->xp, (const char *)data, (int)len, 0)` and returns `SP_FEED_OK`.

- [ ] **Step 5: Run tests to verify pass**

Run the three commands from Step 3. Expected: `100% tests passed`.

- [ ] **Step 6: Commit**

```bash
git init
git config user.name "Stanza Parser"
git config user.email "stanzaparser@localhost"
git add CMakeLists.txt .gitignore include/stanza_parser.h src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: scaffold parser and emit stream open events"
```

---

### Task 2: Arena tree, stanza events, stream close, chunk boundaries

**Files:**
- Modify: `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: full API and test recorder from Task 1.
- Produces: `sp_node` trees for top-level elements; no new public symbols.

- [ ] **Step 1: Write failing tests**

`test_stanza_event_and_tree`: feed the Task 1 header, then `<message from='romeo@example.net' to='juliet@im.example.com' type='chat' id='m1'><body>Hi &amp; bye</body></message>`, then `</stream:stream>`. Assert event kinds `{STREAM_OPEN, STANZA, STREAM_CLOSE}`; stanza root local `message`, ns `jabber:client`, attrs `from`, `to`, `type`, `id`; one child with local `body`, text `Hi & bye`.

`test_chunk_boundaries`: feed the same byte string one byte per `sp_parser_feed` call. Assert the recorded events equal `test_stanza_event_and_tree` exactly.

`test_crlf_split_chunk` (Review Focus 4): feed the Task 1 header plus `<message><body>a\r\nb</body></message>`, splitting the call immediately after `\r`. Assert the stanza child text is `a\nb`.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL on event count/kinds (no stanza or close events).

- [ ] **Step 3: Implement arena tree and event emission**

Use a bump arena in `sp_parser`, reset after each emitted event. Element handlers push a `sp_node` with attribute array (split expanded names on `\xFF`; unprefixed attributes get `ns == ""`). Character-data handler appends decoded text to the current node's text buffer, capped at `SP_MAX_TEXT_BYTES`. At a depth-2 end handler emit `SP_EV_STANZA`; at the depth-1 end handler emit `SP_EV_STREAM_CLOSE`. Pop nodes before resetting the arena. Ignore character data at depth 1 when it is XML whitespace only.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed` (all four tests).

- [ ] **Step 5: Commit**

```bash
git add src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: emit stanza trees and handle chunk boundaries"
```

---

### Task 3: Classify non-stanza top-level elements

**Files:**
- Modify: `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: depth-2 event emission from Task 2.
- Produces: `SP_EV_OTHER_TOP` for all depth-2 elements not matching the stanza rule.

- [ ] **Step 1: Write failing tests**

`test_top_level_kinds`: feed the Task 1 header, then `<stream:features><starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/></stream:features>`, `<starttls xmlns='urn:ietf:params:xml:ns:xmpp-tls'/>`, `<auth xmlns='urn:ietf:params:xml:ns:xmpp-sasl' mechanism='PLAIN'>AGp1bGlldABwYXNz</auth>`, `<r xmlns='urn:xmpp:sm:3'/>`, then close. Assert kinds `{STREAM_OPEN, OTHER_TOP, OTHER_TOP, OTHER_TOP, OTHER_TOP, STREAM_CLOSE}` and each root local/ns.

`test_namespace_override_classification` (Review Focus 2): feed a depth-2 element `<message xmlns='urn:example:not-xmpp'><body>x</body></message>` and assert `SP_EV_OTHER_TOP`, not `SP_EV_STANZA`. Also assert a nested `<message xmlns='jabber:client'/>` inside an extension element produces no event.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL — those elements are currently reported as stanzas.

- [ ] **Step 3: Implement classification**

In the depth-2 end handler, set kind to `SP_EV_STANZA` only when local is `message`, `presence` or `iq` **and** ns is `jabber:client` or `jabber:server`; otherwise `SP_EV_OTHER_TOP`. Use expat's expanded names; do not inspect prefixes.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed`.

- [ ] **Step 5: Commit**

```bash
git add src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: classify stanzas versus stream-level elements"
```

---

### Task 4: Reject restricted XML

**Files:**
- Modify: `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: error event shape (`SP_EV_ERROR` with `error` field) from Task 1's header.
- Produces: `SP_FEED_FATAL` and one `SP_ERR_RESTRICTED_XML` event for prohibited constructs.

- [ ] **Step 1: Write failing tests**

For each input, start with the Task 1 header and assert one `SP_EV_ERROR` with `error == SP_ERR_RESTRICTED_XML` and `sp_parser_feed` returning `SP_FEED_FATAL`:
`test_comment_rejected` (`<!--x-->`), `test_pi_rejected` (`<?foo bar?>`), `test_doctype_rejected` (`<!DOCTYPE stream:stream>`), `test_entity_decl_rejected` (`<!ENTITY x "y">`), `test_entity_ref_rejected` (`&x;`). Also assert a second `feed` call emits no event. Task 2's `&amp;` test proves predefined entities still decode.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL — no error event is emitted.

- [ ] **Step 3: Implement rejection handlers**

Register `XML_SetCommentHandler`, `XML_SetProcessingInstructionHandler`, `XML_SetStartDoctypeDeclHandler`, `XML_SetEntityDeclHandler`, `XML_SetUnparsedEntityDeclHandler`, `XML_SetExternalEntityRefHandler` and `XML_SetSkippedEntityHandler` to set `p->error = SP_ERR_RESTRICTED_XML` and call `XML_StopParser(p->xp, XML_FALSE)`. Call `XML_SetParamEntityParsing(p->xp, XML_PARAM_ENTITY_PARSING_NEVER)`; also map expat's `XML_ERROR_UNDEFINED_ENTITY` to `SP_ERR_RESTRICTED_XML` so `&x;` without a declaration is rejected. When `XML_Parse` returns error/suspended with `p->error` set, emit one `SP_EV_ERROR`, destroy the expat parser, and make every later `feed` return `SP_FEED_FATAL` without events.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed`.

- [ ] **Step 5: Commit**

```bash
git add src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: reject XMPP-prohibited XML constructs"
```

---

### Task 5: Encoding, well-formedness and whitespace

**Files:**
- Modify: `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: fatal-error path from Task 4.
- Produces: correct error condition for encoding and XML syntax failures; no event for inter-stanza whitespace.

- [ ] **Step 1: Write failing tests**

`test_non_utf8_decl` — `<?xml version='1.0' encoding='ISO-8859-1'?>` then a header: expect `SP_EV_ERROR` / `SP_ERR_UNSUPPORTED_ENCODING`.

`test_malformed_xml` — header then `<message><body></message>`: expect `SP_EV_ERROR` / `SP_ERR_NOT_WELL_FORMED`.

`test_inter_stanza_whitespace` — header, `  \n\t `, a message, close: expect exactly `{STREAM_OPEN, STANZA, STREAM_CLOSE}`.

`test_standalone_no_is_tolerated` (Review Focus 3) — `<?xml version='1.0' standalone='no'?>` then header: expect `STREAM_OPEN` and no error.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL on error kind/count.

- [ ] **Step 3: Implement encoding and error mapping**

Register `XML_SetXmlDeclHandler`: reject any `encoding` whose bytes are not a case-insensitive match for `UTF-8` (a NULL encoding is accepted); ignore `standalone`. Set `p->error = SP_ERR_UNSUPPORTED_ENCODING` and stop parsing on mismatch. On any remaining expat error with no specific error set, use `SP_ERR_NOT_WELL_FORMED`. Confirm whitespace-only character data at depth 1 is ignored (Task 2 behavior), while whitespace inside an element is retained as text.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed`.

- [ ] **Step 5: Commit**

```bash
git add src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: enforce UTF-8 and report XML errors"
```

---

### Task 6: Stream restarts and clean close

**Files:**
- Modify: `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: parser lifecycle from Tasks 1–5.
- Produces: `SP_EV_STREAM_REPLACED` and a fresh parser for the new header.

- [ ] **Step 1: Write failing tests**

Use `H` = `<?xml version='1.0'?><stream:stream xmlns:stream='http://etherx.jabber.org/streams' xmlns='jabber:client' version='1.0'>`.

`test_restart_with_declaration`: feed `H` + `<proceed xmlns='urn:ietf:params:xml:ns:xmpp-tls'/>` + `H` + `<message id='after'><body>ok</body></message>` in one call. Assert kinds `{STREAM_OPEN, OTHER_TOP, STREAM_REPLACED, STREAM_OPEN, STANZA}`.

`test_restart_without_declaration`: same but the second header has no XML declaration; assert the same kinds.

`test_restart_split_at_every_byte`: repeat `test_restart_with_declaration` feeding one byte per call; assert identical events.

`test_cdata_markers_are_text` (Review Focus 1): feed `H` + `<message><body><![CDATA[<stream:stream <?xml version='1.0'?>]]></body></message>`; assert one `STANZA` and body text equal to the CDATA payload, with no `STREAM_REPLACED`.

`test_clean_close`: feed `H` + `</stream:stream>` + `H`; assert `{STREAM_OPEN, STREAM_CLOSE, STREAM_OPEN}`.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL — expat reports junk after document element and no replacement event.

- [ ] **Step 3: Implement restart detection**

Add a between-streams state: skip XML whitespace until the first other byte, then create the expat parser and feed from that byte. While a stream is open, `sp_parser_feed` scans only the bytes about to be handed to expat for `<?xml` or `<stream:stream` outside CDATA (track CDATA with `XML_SetStartCdataSectionHandler` / `XML_SetEndCdataSectionHandler`); never scan ahead of bytes already fed, so a CDATA flag is current. Carry up to 16 trailing bytes between calls so a split marker is found. On a marker: emit `SP_EV_STREAM_REPLACED` with `root == NULL`, free the expat parser, enter between-streams state, and continue processing from the marker byte in the same call.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed`.

- [ ] **Step 5: Commit**

```bash
git add src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: handle stream restarts on the same connection"
```

---

### Task 7: Resource limits and end-to-end FSM flow

**Files:**
- Modify: `include/stanza_parser.h`, `src/stanza_parser.c`, `tests/test_stanza_parser.c`

**Interfaces:**
- Consumes: all previous tasks.
- Produces: `SP_ERR_RESOURCE_LIMIT` for oversized input; verified event sequence for a full negotiation flow.

- [ ] **Step 1: Write failing tests**

`test_depth_limit` — header + 65 nested `<x>` elements: expect `SP_EV_ERROR` / `SP_ERR_RESOURCE_LIMIT`.

`test_text_limit` — header + `<message><body>` + 1048577 `a` bytes: expect `SP_ERR_RESOURCE_LIMIT`.

`test_callback_abort` (Review Focus 5) — header + two messages; the callback returns 1 after the first stanza. Assert no further events are emitted and `feed` returns `SP_FEED_OK`.

`test_full_fsm_flow` — feed one continuous string with the Task 1 header, `<stream:features><starttls .../></stream:features>`, `<starttls .../>`, a restart header, `<auth mechanism='PLAIN'>...</auth>`, `<success .../>`, a restart header, an IQ bind stanza, and a chat message, then close. Assert the exact kind sequence and that the final message's tree contains `body`.

- [ ] **Step 2: Run tests to verify failure**

Run the Task 1 Step 3 commands. Expected: FAIL — no cap errors, callback abort ignored.

- [ ] **Step 3: Implement caps and abort**

Define `SP_MAX_DEPTH 64` and `SP_MAX_TEXT_BYTES 1048576` in `include/stanza_parser.h`. In the start handler, exceed-depth sets `SP_ERR_RESOURCE_LIMIT` and stops parsing; the character-data handler caps accumulated text at the same value. When the event callback returns nonzero, stop parsing without setting an error and return `SP_FEED_OK`. Keep the fatal state only for error events.

- [ ] **Step 4: Run tests to verify pass**

Run the Task 1 Step 3 commands. Expected: `100% tests passed`.

- [ ] **Step 5: Commit**

```bash
git add include/stanza_parser.h src/stanza_parser.c tests/test_stanza_parser.c
git commit -m "feat: cap resource use and verify full negotiation flow"
```
