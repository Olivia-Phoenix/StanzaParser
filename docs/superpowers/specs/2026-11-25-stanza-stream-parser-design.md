# Stanza Stream Parser — Design

Date: 2026-11-25. Status: approved in conversation.

## Intent

Provide a C library that sits between a TCP socket and the XMPP server's finite state
machine (FSM). Bytes go in via `feed`; structured events come out; the FSM drives TLS,
SASL, bind and stanza routing from those events. This is on the hot path, so no general
XML DOM and no retained raw bytes.

Primary sources: RFC 6120 (linked from <https://xmpp.org/extensions/>), W3C XML 1.0
Fifth Edition (<https://www.w3.org/TR/REC-xml/>). Expat's API docs are an implementation
reference only.

## Goals

- One event per top-level element of the XML stream: stream headers/closes/replacements,
  stanzas, and stream-level elements (`<features/>`, `<starttls/>`, SASL, `<r/>`, …).
- Events carry a decoded tree: local name, namespace URI, attributes and character data.
- Incremental: arbitrary TCP chunk boundaries, including multi-byte UTF-8 and tags split
  across calls.
- Enforce XMPP's XML restrictions and report the matching stream-error condition.

## Non-goals

- Sockets, TLS, SASL, authentication, resource binding, stanza routing, serialization.
- Arbitrary XML documents, DTDs, custom entities, encodings other than UTF-8.
- Retaining original wire bytes (signing, replay, XEP-0198 resumption) — explicitly not
  needed by the FSM.

## Constraints from the specs

- RFC 6120 §4.1: a stanza is a depth-1 element named `message`, `presence` or `iq`
  qualified by `jabber:client` or `jabber:server`. Other depth-1 elements are not stanzas.
- RFC 6120 §4.3.3: TLS and SASL restart the stream *without* a closing `</stream>` tag;
  a new `<stream:stream>` follows on the same TCP connection.
- RFC 6120 §11.1: comments, PIs, DTD subsets and entity references other than the five
  predefined ones are prohibited; receipt must close the stream with `restricted-xml`.
- RFC 6120 §11.5/11.6: an XML declaration is allowed; only UTF-8 is allowed; `standalone='no'`
  may be ignored. §11.7: whitespace between top-level elements is allowed.
- RFC 6120 §4.8.5: the stream namespace must carry a prefix. This implementation accepts
  only the conventional prefix `stream` — an allowance the RFC explicitly permits.
  `shortcut: other stream prefixes get a bad-format error, upgrade if federation with
  such a peer is needed`.
- XML 1.0 §2.11: CRLF and bare CR in character data normalize to LF.

## Approaches considered

1. **Expat in push mode** (chosen). Expat supplies XML well-formedness, UTF-8 validation,
   character references, CDATA and namespace scoping in C. XMPP's prohibitions are three
   reject handlers plus disabled parameter-entity parsing. We build a small arena tree
   for one top-level element at a time.
2. Hand-rolled incremental scanner. No dependency, but we would own XML 1.0 name ranges,
   character references, attribute normalization, UTF-8 checks and namespace scope; a
   conformance bug becomes a stream error on hostile input.
3. libxml2 push parser. Larger and brings the DTD/entity machinery XMPP forbids.

## Decisions

- Public API: opaque `sp_parser`, `sp_parser_create(callback, userdata)`,
  `sp_parser_feed(p, bytes, len)`, `sp_parser_destroy(p)`. `feed` emits zero or more events
  synchronously and returns OK or FATAL.
- Events: `SP_EV_STREAM_OPEN`, `SP_EV_STREAM_CLOSE`, `SP_EV_STREAM_REPLACED`,
  `SP_EV_STANZA`, `SP_EV_OTHER_TOP`, `SP_EV_ERROR`. `SP_EV_STREAM_OPEN` fires at the
  header's start tag so the FSM can reply before children arrive; all other events fire
  when the top-level element closes.
- Stream header events are emitted at depth 1; other events at depth 2. Deeper elements
  are tree nodes only, so a nested `<message/>` never produces a stanza event.
- Memory: one bump arena per emitted event, reset when the callback returns. Event data
  is valid **only inside the callback**; the FSM copies anything it retains.
- Restart detection: while a stream is open, `<?xml` or the literal `<stream:stream`
  outside CDATA marks a replacement. Emit `SP_EV_STREAM_REPLACED`, discard the expat
  parser, and reprocess the marker as the start of a fresh stream. Proper `</stream:stream>`
  emits `SP_EV_STREAM_CLOSE` and returns to the between-streams state.
- Fixed resource caps: depth 64, accumulated text per element 1 MiB. Exceeding either
  emits `SP_EV_ERROR` with `resource-constraint`.
- Error mapping: XML well-formedness failures → `not-well-formed`; prohibited constructs
  → `restricted-xml`; non-UTF-8 declaration → `unsupported-encoding`; caps →
  `resource-constraint`. After an error event the parser is permanently fatal.

## Left to the implementer

- Choice of internal arena growth strategy and node-array layout.
- Exact mapping of individual expat error codes, as long as the four conditions above
  are produced.
- Build system details; CMake with `find_package(EXPAT)` is the baseline on Windows
  (vcpkg expat) and Linux (libexpat-dev).
