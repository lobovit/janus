<p align="center">
  <img src="assets/logo.png" alt="Janus" width="320">
</p>

<h1 align="center">Janus</h1>

<p align="center">
  A fast, strict, cross-platform reverse proxy and gateway written in C.
</p>

<p align="center">
  <img alt="CI" src="https://github.com/lobovit/janus/actions/workflows/ci.yml/badge.svg">
  <img alt="Latest release" src="https://img.shields.io/github/v/release/lobovit/janus?label=release">
  <img alt="License: GPL v3" src="https://img.shields.io/badge/License-GPLv3-blue.svg">
  <img alt="C11" src="https://img.shields.io/badge/C-C11-00599C.svg">
  <img alt="Platforms" src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20BSD-lightgrey.svg">
  <img alt="Status" src="https://img.shields.io/badge/status-pre--1.0-c9a24b.svg">
</p>

---

Janus is a reverse proxy and gateway written in C11. It follows NGINX's runtime
model (worker threads, polling accept loops, pooled memory and streaming
upstreams) and Caddy's configuration model (one canonical JSON document, a
Caddyfile-like adapter, and validation before anything is applied).

The request path rejects malformed or ambiguous input before it reaches a
handler. HTTP/1.1 and HTTP/2 downstream connections are supported, including
TLS, h2c and multiplexed reverse proxying to asynchronous HTTP/1.1/TLS
upstreams. Tagged binaries are published on the releases page.

## Why Janus

| Feature | What it does |
|---|---|
| Strict default | Rejects request smuggling patterns, bounds headers and bodies, requires `Host`, normalizes URIs, and blocks path traversal. |
| Streaming proxy | Parses and streams upstream responses with `Content-Length`, chunked or close-delimited framing. |
| HTTP/2 downstream | h2c and TLS ALPN `h2`, HPACK, CONTINUATION, flow control, trailers, GOAWAY/RST and SETTINGS timeout handling. |
| Multiplexed proxy | Concurrent H2 streams over asynchronous HTTP/1.1 and TLS upstreams. |
| Client keep-alive | Keeps HTTP/1.1 clients reusable when a proxied response is self-delimited. |
| Safe framing | Strips hop-by-hop headers in both directions, including headers named by `Connection`. |
| Load balancing | Round-robin, weighted, random and client-IP hash selection, with upstream failover. |
| Upstream pooling | Reuses idle upstream connections and discards stale sockets before a request. |
| Upstream TLS | HTTPS backends with SNI, hostname verification and pooled TLS sessions. |
| Listener TLS | SNI multi-certificate, mTLS modes with CA/CRL and verify depth, Host/SNI 421 enforcement. |
| Health checks | Passive failure ejection plus optional active HTTP probes, with idempotent retries. |
| Metrics | Prometheus-style counters on the admin listener (`/metrics`) plus `/healthz`. |
| Two config styles | Caddyfile-like syntax or canonical JSON with fail-closed validation. |
| Cross-platform | Windows and POSIX with Clang or GCC, shared listeners and worker threads. |
| Explicit errors | Negative errno values, explicit limits/timeouts and bounded queues. |

## Quick start

Requirements: Clang, GNU Make, and a C11 toolchain. GCC is supported as a
fallback. TLS needs OpenSSL and is enabled with `make TLS=1`. Prebuilt
TLS-enabled binaries are available on the
[releases page](https://github.com/lobovit/janus/releases).

```sh
make

# Optional TLS-enabled build
make TLS=1

./build/debug/janus validate --config examples/Caddyfile
./build/debug/janus run      --config examples/Caddyfile
```

On Windows:

```powershell
.\build\debug\janus.exe run --config examples\Caddyfile
```

`janus run` serves until `Ctrl+C` (`SIGINT`/`SIGTERM`). On POSIX, `SIGHUP`
reloads the config; an invalid reload keeps the running config.

## Configuration

Both adapters produce the same validated internal model.

### Caddyfile-like

```caddyfile
{
    admin 127.0.0.1:2019
    workers 2

    log {
        level info
        format json
    }

    limits {
        max_body_bytes 1048576
        max_header_bytes 16384
        h2_settings_timeout_ms 10000
        h2_idle_timeout_ms 60000
    }

    timeouts {
        client_idle_ms 30000
        upstream_connect_ms 30000
        upstream_io_ms 30000
        pool_idle_ms 30000
        poll_interval_ms 500
    }

    proxy {
        backlog 128
        max_idle_per_upstream 16
        max_idle_total 128
        max_upstream_header_bytes 65536
    }
}

:8080 {
    respond "janus is running" 200
}

127.0.0.1:8081/api/* {
    reverse_proxy 127.0.0.1:9000 https://127.0.0.1:9001 h2c://127.0.0.1:9002 {
        lb_policy round_robin
        lb_retries 2
        lb_retry_delay_ms 200
        lb_retry_backoff on
        health_uri /healthz
        health_interval_ms 10000
        health_timeout_ms 2000
    }
}

:8443 {
    tls certs/site.pem certs/site-key.pem
    respond "secure" 200
}
```

`https://host:port` enables upstream TLS with verification. `h2c://host:port`
enables an explicit HTTP/2 cleartext upstream. JSON upstreams can use `"tls"`,
`"tls_verify"`, `"tls_server_name"` and `"h2c"`. Retries can be delayed with
`lb_retry_delay_ms`; `lb_retry_backoff on` doubles the delay per retry up to
60 seconds. The wait is non-blocking.

Listener mTLS uses `tls_client_auth` with `none`, `request`, `require`,
`optional_no_ca`, `request_any`, `require_any`, `verify_if_given` or
`require_and_verify`, plus `tls_client_ca`, optional `tls_client_crl` and
`tls_verify_depth`. `request`/`require` verify against the CA; the `_any` modes
only ask for or require a certificate without trusting it. When client
authentication is active, Host/:authority must match the TLS SNI or Janus
returns 421.

```caddyfile
:9443 {
    tls certs/site.pem certs/site-key.pem
    tls_client_auth require_and_verify
    tls_client_ca certs/client-ca.pem
    tls_client_crl certs/client-ca.crl
    tls_verify_depth 4
    respond "mutual" 200
}
```

### Canonical JSON

```json
{
  "workers": 2,
  "admin": { "listen": "127.0.0.1:2019" },
  "limits": {
    "max_body_bytes": 1048576,
    "h2_settings_timeout_ms": 10000,
    "h2_idle_timeout_ms": 60000
  },
  "apps": {
    "http": {
      "servers": [
        {
          "listen": ["127.0.0.1:8080"],
          "routes": [
            {
              "handle": [
                { "handler": "respond", "body": "janus is running", "status": 200 }
              ]
            }
          ]
        }
      ]
    }
  }
}
```

Use `janus adapt` to print the canonical JSON for any supported input:

```sh
janus adapt --config examples/Caddyfile
```

When an `admin` block is configured, `GET /metrics` and `GET /healthz` are
served on that listener. Without `admin`, the admin listener is disabled.

## HTTP/2 status

Implemented:

- h2c prior knowledge and TLS ALPN `h2`.
- HPACK static/dynamic tables and Huffman coding.
- SETTINGS, WINDOW_UPDATE, PING, GOAWAY and RST_STREAM handling.
- Request/response flow control, trailers and interim 1xx handling.
- Early `Content-Length` vs DATA overrun rejection.
- Downstream multiplexing with asynchronous HTTP/1.1 and TLS upstreams.
- Native upstream HTTP/2 over TLS ALPN and explicit h2c, with asynchronous
  multiplexed streams, retries and connect-time failover.

Known limitations:

- HTTP/3, WebSocket/Upgrade and CONNECT tunnels are not implemented.
- gRPC is not implemented yet.
- Upstream client certificates/mTLS, ACME and certificate automation are not
  implemented yet.

## CLI

| Command | What it does |
|---|---|
| `janus run --config <file>` | Validate and serve |
| `janus validate --config <file>` | Parse and validate only |
| `janus adapt --config <file>` | Print canonical JSON |
| `janus version` | Print version |
| `janus help [command]` | Global or per-command help |

Options: `--config`/`-c`, `--adapter`/`-a` (`json` or `caddyfile`), and
`--help`/`-h` on every command. `--config=FILE` and `-cFILE` are accepted. When
the adapter is omitted, `.json` selects JSON and anything else selects Caddyfile.

## Security model

- Strict parsing: duplicate `Host`/`Content-Length`/`Transfer-Encoding`,
  `CL+TE`, obs-fold, bare CR/LF, NUL and control bytes are rejected.
- Bounded resources: request line, header block/count, body, chunk line,
  trailers, H2 output queue, settings timeout and idle timeout.
- Path safety: percent-decoding, dot-segment removal and root-escape rejection
  happen once, in one place.
- Response integrity: header names/values are validated before writing, and
  handlers cannot inject framing headers.
- Config validation: unknown fields, wrong types and empty collections are
  rejected before runtime state is built.
- TLS: optional TLS 1.2+ termination; certificate/key pairs are checked before
  listeners start. Optional mTLS verifies the client purpose/EKU, chain depth,
  CA and CRL, and enforces Host/SNI consistency to prevent domain fronting.
- Upstream hardening: only 103 interim responses are accepted; unsupported 1xx,
  invalid status reasons and invalid field values are rejected. CR/LF/NUL are
  blocked both when parsing and when serializing headers/trailers.
- Upstream hygiene: hop-by-hop and `Connection`-nominated headers are removed,
  and `X-Forwarded-*` values are rebuilt instead of trusted.

## Status

Implemented:

- Strict HTTP/1.1 parsing, URI/host normalization and body decoding.
- Safe response writer and canonical error pages.
- JSON and Caddyfile-like configuration with validation and adaptation.
- Router with host/path/method matchers.
- Worker-thread runtime with shared listeners and signal shutdown.
- Streaming reverse proxy with keep-alive, pooling, health, retries, failover
  and load balancing.
- Listener TLS with SNI multi-certificate and mTLS client authentication,
  upstream TLS/SNI.
- HTTP/2 downstream and multiplexed native upstream H2 with async retries and
  failover.
- Admin `/metrics` and `/healthz`.

Planned next:

- HTTP/3/QUIC.
- Certificate management (ACME, watchers) and richer TLS policy controls.
- xDS-style discovery, Kubernetes integration and richer observability.
- Soak/load testing and external security review.

## Development

Build, test, style and contribution details live in
[CONTRIBUTING.md](CONTRIBUTING.md). Release history lives in
[CHANGELOG.md](CHANGELOG.md). Tagged releases are built by
`.github/workflows/release.yml` with TLS enabled.

## License

GNU General Public License v3.0. See [LICENSE](LICENSE).
