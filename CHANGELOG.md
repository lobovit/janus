# Changelog

All notable changes to Janus are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html) with the
pre-1.0 convention that breaking changes bump the minor version.

## [Unreleased]

### Added

- Configurable upstream retry delay and optional exponential backoff, applied
  without blocking the worker event loop.
- Strict Edge MVP: upstream 103 interim responses are accepted and discarded,
  unsupported/invalid 1xx and status reason phrases are rejected.
- RFC 9110 field-value validation rejects leading/trailing SP/HTAB and invalid
  control bytes on HTTP/1.1, HTTP/2 and trailers.
- HTTP/2 upstream responses now reject duplicate/out-of-order pseudo-headers,
  connection-specific headers, invalid status codes, malformed trailers,
  excessive interim responses and DATA on bodyless responses.
- Upstream response header count is bounded independently of header bytes.
- Upstream protocol rejections are exposed through
  `janus_metrics_upstream_protocol_errors`.
- HTTP/2 trailers from clients are accepted and validated without treating
  them as a protocol error.

### Security

- Header and trailer serialization rejects CR, LF, NUL and invalid field names
  at both HTTP/1.1 and HPACK emission points.

### Fixed

- Release completed HTTP/2 streams once both request and response sides are
  closed, so a long-lived connection can serve more than the initial
  concurrent-stream limit. Stream objects now keep stable addresses while
  response flow-control windows are attached.

## [v0.1.3] - 2026-12-04

### Added

- TLS SNI with multiple certificates per listener, including wildcard names.
- mTLS client certificate authentication with `none`, `request`, `require`,
  `optional_no_ca`, `request_any`, `require_any`, `verify_if_given` and
  `require_and_verify` modes, client CA and CRL files and a verification depth.
- Client certificate verification enforces the TLS client purpose/EKU, and
  HTTP/1.1 access logs include the verified identity and SHA-256 fingerprint.
- HTTP/1.1 and HTTP/2 requests over mTLS listeners are rejected with 421 when
  the Host/:authority does not match the TLS SNI name.
- TLS contexts are rebuilt on SIGHUP reload, so certificate, SNI and mTLS
  changes apply without restarting.
- Integration tests and fixtures for SNI selection, mTLS enforcement, optional
  client certificates, Host/SNI mismatch checks and HTTP/2 mTLS.
- Fuzzing dictionaries for HTTP/1, JSON, HPACK and HTTP/2, plus a stateful
  HPACK harness that decodes two blocks per input.

### Fixed

- Resume HTTP/2 proxy body delivery when a blocked stream window reopens and
  the upstream body was already buffered.
- Return HTTP/2 stream flow-control credit for DATA padding.
- Forward a single canonical `X-Request-ID` even when the client sends invalid
  or duplicate values.
- Reject trailing bytes after HPACK header and trailer blocks on downstream and
  upstream HTTP/2 paths.

## [v0.1.2] - 2026-12-03

### Added

- Non-blocking, multiplexed HTTP/2 upstream client with per-worker session
  pooling, flow control, SETTINGS/GOAWAY/RST handling and h2c prior knowledge.
- Async upstream retries and connect-time failover gated by method idempotency
  and whether request body bytes were sent.
- Upstream H2 selection for TLS upstreams via ALPN `h2`; HTTP/1.1 remains the
  fallback when the server negotiates `http/1.1`.
- C and Python coverage for async h2c upstream requests, POST flow control,
  multiplexing and failover.
- Non-blocking per-worker event loop: each worker polls many HTTP/1.1 and
  HTTP/2 downstream connections plus async upstreams, performs TLS and h2c
  preface setup without blocking, and drains active connections for up to five
  seconds on stop or reload.
- Python coverage for two concurrent HTTP/1.1 and two concurrent HTTP/2
  connections served by a single worker.
- Request IDs: preserve an incoming `X-Request-ID` or generate one, forward it
  upstream, return it downstream and include it with duration in the HTTP/1.1
  access log.
- Per-upstream attempt and failure counters exposed through `/metrics`, with
  active health probes excluded from request counters.
- Thread-safe DNS result cache for `janus_net_connect` keyed by host:port,
  with a configurable TTL for tests and reuse of the last `getaddrinfo` list.
- POSIX `master_process on`: a forking master supervises one process per worker,
  uses `SO_REUSEPORT`, applies `RLIMIT_NOFILE`, drops `setgid`/`setuid` after
  binding, restarts on unexpected worker exit and reloads by draining the old
  generation before loading the new configuration. Admin and active health run
  only in the first worker; Windows keeps the threaded model.
- `fuzz_h2_conn` libFuzzer harness for HTTP/2 frame and connection state,
  included in `fuzz-smoke`, plus a small seed corpus.

### Changed

- Async TLS upstream now advertises `h2,http/1.1` and adopts HTTP/2 when the
  server selects ALPN `h2`; otherwise it keeps the asynchronous HTTP/1.1 path.

### Fixed

- Bound HTTP/2 header continuation count and compressed header-block bytes on
  both the downstream connection and the async upstream client, preventing
  unbounded memory growth from CONTINUATION floods.
- Give HTTP/2 async sessions a single fd/TLS ownership contract so allocation
  failures cannot double-close the socket or leak the TLS connection.
- Force-kill master worker processes after a 10-second drain deadline so a
  worker stuck in a blocking syscall cannot hang reload or shutdown.
- Size the per-upstream metrics line for long upstream addresses so `/metrics`
  cannot fail on truncation.
- Flush the DNS result cache during `janus_net_shutdown`.

## [v0.1.1] - 2026-12-03

### Fixed

- Defer HTTP/2 response `END_STREAM` until pending DATA is drained by flow
  control, preventing stalled large async proxy responses.
- Mark fixed-length async upstream bodies as complete when the final byte is
  consumed, avoiding a keep-alive upstream deadlock.

### Changed

- Refresh README and CONTRIBUTING for the v0.1 release surface.
- Run the Python black-box suite as a CI gate on Linux/Clang and Windows/Clang,
  with coverage for HTTP/1.1 framing, proxy retries, H2 flow control, reset,
  trailers, multiplexing and TLS/ALPN.
- Fix the release workflow to check out the repository before publishing assets.
## [v0.1.0] - 2026-12-03

### Added

- Strict HTTP/1.1 request parsing with bounded headers, bodies, chunk lines and
  trailers.
- URI/host normalization and path traversal rejection.
- Safe response writer with `Content-Length`, chunked and close-delimited
  framing.
- JSON configuration plus a Caddyfile-like adapter with fail-closed validation.
- First-match router with host, path and method matchers.
- Worker-thread runtime with shared listeners and signal shutdown.
- Streaming reverse proxy with hop-by-hop filtering, client keep-alive and
  upstream failover.
- Round-robin, weighted, random and client-IP hash load balancing.
- Idle upstream connection pooling with stale-socket checks.
- Passive upstream health, configurable `max_fails`/`fail_timeout_ms`, and
  active HTTP health probes with `health_uri`.
- Idempotent request retries with configurable `retries`.
- Optional TLS 1.2+ client termination with OpenSSL (`make TLS=1`).
- POSIX `SIGHUP` config reload; invalid reloads keep the running config.
- Table-driven CLI parsing with per-command help and inline option values.
- Runtime-configurable HTTP limits, client/upstream/pool timeouts, listener
  backlog and upstream pool sizing via `limits`, `timeouts` and `proxy` blocks.
- Seed corpora for the HTTP and JSON fuzz targets.
- HTTPS upstreams with SNI, hostname verification, `tls_verify` override and
  pooled TLS sessions.
- Admin `/metrics` and `/healthz` endpoints with request, connection, byte and
  upstream-error counters.
- HTTP/2 foundation: frame-header codec, incremental preface validation, frame
  payload validation, HPACK static/dynamic tables and Huffman encoding/decoding,
  RFC 7541 vectors, bounded dynamic table resizing, SETTINGS parsing/encoding,
  connection preface/SETTINGS
  exchange, pluggable stream-frame dispatch, HTTP/2 request-header translation
  with RFC 9113 pseudo-header/value validation, Cookie joining, Host fallback
  when :authority is absent, HTTP/2 error codes plus GOAWAY/RST_STREAM encoding,
  stream state tracking, CONTINUATION sequencing, a refused-stream flood cap,
  connection/stream flow control with SETTINGS_INITIAL_WINDOW_SIZE adjustment,
  an H2 response writer with CONTINUATION/DATA/trailers, h2c/ALPN listener
  wiring, request dispatch to router/respond and reverse_proxy over H2 with
  buffered request bodies, queued outbound flow control, fragmented h2c preface
  detection, request/response trailer forwarding, interim 1xx handling, early
  Content-Length overrun rejection, RST_STREAM(STREAM_CLOSED) for HEADERS after
  END_STREAM, SETTINGS ACK timeout with GOAWAY(SETTINGS_TIMEOUT), and native
  upstream HTTP/2 over TLS ALPN and h2c with SETTINGS/window flow control,
  including streamed request bodies across flow-control windows, plus TLS ALPN
  negotiation and an HPACK fuzz target. Concurrent multiplexing is implemented for HTTP/1.1 and TLS upstreams; async upstream H2 remains incomplete.
- Shared cross-platform readiness polling (`janus_poll_wait`) with read/write
  interest and readiness flags, replacing the server-private listener poll.
- Non-blocking HTTP/2 connection serving with a poll-based read/write loop,
  partial output flushing, configurable idle timeout and bounded output queue.
- Async proxy integration into HTTP/2 dispatch, allowing concurrent upstream
  HTTP/1.1 requests over one multiplexed downstream H2 connection, including
  non-blocking TLS handshakes with HTTP/1.1 ALPN.
- Non-blocking connect completion (`janus_net_connect_finish`) and the first
  async proxy state machine for connect, request send, response headers and
  fixed/chunked/close-delimited body streaming.
- Initial black-box Python integration suite for HTTP/1.1, reverse proxy, admin
  and optional h2c, run separately via `make integration`.
- Linux and Windows CI, ASan/UBSan coverage, clang-tidy/static analysis and
  libFuzzer smoke targets.

### Known limitations

- Async upstream HTTP/2 and async retries/failover are not implemented yet.
- Because of the previous item, H2 or h2c upstreams configured explicitly still
  use the blocking proxy path and do not multiplex concurrently.
- The Python interoperability matrix for TLS/H2 is still being expanded.
