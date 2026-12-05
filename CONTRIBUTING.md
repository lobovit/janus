# Contributing to Janus

Thanks for helping build Janus. This document covers the development workflow,
architecture, quality gates and contribution expectations. For a product overview
see [README.md](README.md).

## Toolchain

- **Clang** is the primary compiler; **GCC** is supported as a fallback.
- **GNU Make** drives the build. On Windows, use the LLVM toolchain or the
  MinGW-w64 toolchain (the Makefile selects a working compiler).
- No external C libraries are required by the default build. TLS is opt-in:
  `make TLS=1` requires OpenSSL (and `pkg-config` on POSIX).
- The code is C11 and must compile cleanly on Windows and Linux.

## Build and test

```sh
make                 # debug build
make release         # optimized build with hardening
make test            # unit tests (debug profile)
make check           # format-check + tests + AddressSanitizer
make asan            # tests under ASan (and UBSan on POSIX)
make ubsan           # tests under UBSan (POSIX)
make tsan            # tests under TSan (POSIX)
make coverage        # coverage-instrumented tests
make format          # apply clang-format
make format-check    # verify formatting
make lint            # clang-tidy (user code must be warning-free)
make analyze         # Clang static analyzer
make fuzz-http1      # libFuzzer HTTP parser harness (POSIX)
make fuzz-json       # libFuzzer JSON parser harness (POSIX)
make TLS=1 test      # build/test with OpenSSL client TLS
make integration     # Python black-box suite (requires h2)
make help            # all targets
```

Profiles live under `build/<profile>/`. The Windows test runner automatically
adds the LLVM sanitizer runtime directory to `PATH`; the ASan runtime is not
vendored.

CI runs Linux (Clang and GCC) and Windows (Clang) jobs. The Linux Clang and
Windows Clang jobs enable `TLS=1` and run `make integration`; Linux Clang also
runs `make check`, `make analyze`, `make lint`, `make release` and a short
`make fuzz-smoke`. Linux GCC stays TLS=0. Formatting is pinned to clang-format 22.1.8 so every
runner agrees with the repository style.

## Source layout

```text
include/janus/          public headers
  core/                 error, logging, memory pools, buffers, deadlines
  platform/             sockets, I/O wrappers, threads/mutexes
  http/                 parser, URI/host, body, response, router, proxy, connection
  config/               JSON, typed config, Caddyfile-like adapter
  server/               listener runtime and worker loop
src/                    implementation mirroring include/
tests/                  unit tests, hostile corpus, fuzz harnesses
examples/               JSON and Caddyfile examples
assets/                 branding
```

## Request path

1. A worker poll loop accepts a connection.
2. `janus_http_parser` validates the request line and headers incrementally.
3. URI/host parsing normalizes the path, validates `Host` and rejects traversal.
4. `janus_http_body_decoder` consumes fixed-length or chunked bodies (and
   validates trailers).
5. `janus_router` selects the first matching route.
6. A handler runs: `respond` or `reverse_proxy`.
7. `janus_http_response` writes a safely framed response.
8. Keep-alive resets the request pool/parser and continues, or the connection
   closes.

HTTP/2 uses the same router/proxy stack through `janus_h2_serve` and
`janus_h2_dispatch`. Its connection loop is non-blocking and can have multiple
streams in flight; asynchronous HTTP/1.1/TLS upstreams are multiplexed. The
blocking upstream H2 path still serializes that stream.

All socket I/O must go through `janus_io_read`/`janus_io_write`. Do not call
`recv`/`send` directly outside `src/platform/`.

## C conventions

- C11, `snake_case`, `janus_`/`JANUS_` prefixes, `_t` typedef suffix.
- Public functions carry Doxygen-style comments; file headers explain purpose.
- Errors use **negative errno**; use `goto cleanup` and release in reverse order.
- Every allocation is checked. Pools are the default lifetime mechanism.
- Validate all inputs at boundaries; never trust lengths from callers.
- Prefer bounded operations (`snprintf`, `memmove`, explicit sizes).
- Keep the hot path free of hidden allocations; use the request pool.
- No dead code, speculative abstractions or unrelated refactors.

Formatting and warnings are enforced:

```sh
make format-check
make lint
```

`clang-format` and `.clang-tidy` are the source of truth for style and static
checks. Treat compiler warnings as errors; do not silence them without a
technical reason.

## Tests

- Unit tests use the in-tree harness in `tests/janus_test.h`.
- Security-sensitive tables live in `tests/test_http_hostile.c`.
- Fuzzing targets are in `tests/fuzz/`; seed corpora live in
  `tests/fuzz/corpus/` and are copied to `build/fuzz/corpus/` before runs.
- Every behavior change needs a test that would fail before the change.
- New parsers or protocol changes must add hostile cases and, where possible,
  extend the fuzz corpus.
- TLS handshake coverage lives in `tests/test_tls.c` and only compiles with
  `TLS=1`; the certificate and key under `tests/fixtures/tls/` are synthetic.
- Black-box integration tests live under `tests/integration/` and use Python 3
  with the `h2` package. Run `make integration`; the suite starts the real
  binary, uses ephemeral ports and covers HTTP/1.1 framing, proxy/retry/pool,
  admin, h2c, HTTP/2 flow control/trailers/reset, multiplexing, TLS/ALPN, SNI,
  mTLS modes/EKU, Host/SNI 421 enforcement and hostile upstream
  status/field-value handling.
- Run `make check`, `make analyze` and relevant fuzz targets before opening a PR.

## Adding features

- **Handler:** add a variant to the config model and a branch in the connection
  dispatcher; keep framing under `janus_http_response`.
- **Matcher:** extend the match model and router; document precedence.
- **Load-balancing policy:** add the config enum/parser and the selection function
  in the proxy; always keep failover behavior.
- **Config adapter:** emit canonical JSON and let the typed validator be the
  single source of truth. Unknown directives/fields must be rejected. Runtime
  tuning belongs in `limits`, `timeouts` or `proxy`, not in C literals.
- **Observability:** counters live in `src/server/metrics.c`; the explicit
  `admin` listener serves `/metrics` and `/healthz`. Do not add a public
  metrics route to normal HTTP listeners.
- **Platform code:** provide both POSIX and Windows implementations or a guarded
  fallback; keep public headers free of platform headers where practical.

## Security

- Do not send known-broken code.
- Treat request smugging, path traversal, header injection, slowloris and
  framing confusion as first-class regressions.
- Never commit secrets, private keys or production certificates. Test fixtures
  are excluded from this rule only when clearly synthetic.
- If you find a vulnerability, do not open a public issue with an exploit. Report
  it privately to the maintainers and include a minimal reproduction.

## Commits and pull requests

- Keep commits focused; do not mix refactors with behavior changes.
- Write a concise message describing the change and its motivation.
- Update tests, examples and documentation in the same change when relevant.
- Ensure `make check` is green before requesting review.
- Pull requests should explain the problem, the design choice, the failure modes
  considered and how the change was verified.

## AI-assisted contributions

AI assistance is welcome, but the human submitter remains responsible:

- Disclose that code or text was AI-assisted.
- Understand every line you submit; do not forward unreviewed output.
- Verify behavior with tests, sanitizers or a reproducible manual procedure.
- Ensure no incompatible or unattributed code is introduced.

## License

By contributing you agree that your contribution is licensed under the project's
GNU General Public License v3.0 (see [LICENSE](LICENSE)).
