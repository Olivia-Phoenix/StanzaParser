# AGENTS.md — StanzaParser

Standalone C11/CMake XML stanza parser library; `XmppConnection` consumes it with
`add_subdirectory`, so keep `XmppConnection`, `StanzaParser`, `StanzaGenerator`,
`xmpp-crypto` and `xmpp-i18n` side by side.

- **Expat dependency:** finds Expat via `find_package(expat 2.6.0 CONFIG REQUIRED)`
  and links `expat::expat` PRIVATE; the config package comes from the shared
  dependency prefix (pinned Expat 2.7.1, and it supplies `XML_STATIC` on MSVC).
  Consumers do not inherit Expat include dirs (`test_stanza_parser` links Expat
  itself).
- **Presets:** `CMakePresets.json` defines `linux-debug`, `linux-release` (asserts
  on), `linux-asan`, `linux-tsan`, `linux-fuzz` (libFuzzer smoke test
  `sp_fuzz_parser`, `-runs=100`, tests off) and `win-debug`.
  Presets enable `SP_WARNINGS_AS_ERRORS`. From the repo: `cmake --preset <p>`,
  `cmake --build --preset <p>`, `ctest --preset <p> --output-on-failure`; or run
  `../xmpp-build/scripts/run-tests.sh` / `run-tests.ps1`. Fuzzing is Linux-only.
- **Tests:** top-level only: `SP_BUILD_TESTS` defaults ON when the repo is the
  top-level project and OFF as an `add_subdirectory` subproject; `enable_testing()`
  and the test targets sit inside that option, so consumers register no Stanza
  tests. Test: `sp_unit` (focused: `ctest --preset linux-debug -R '^sp_unit$'`).
