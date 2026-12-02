<p align="center">
  <img src="assets/logo.png" alt="Janus" width="320">
</p>

<h1 align="center">Janus</h1>

<p align="center">
  A fast, strict, cross-platform reverse proxy and gateway written in C.
</p>

<p align="center">
  <img alt="CI" src="https://github.com/lobovit/janus/actions/workflows/ci.yml/badge.svg">
  <img alt="License: GPL v3" src="https://img.shields.io/badge/License-GPLv3-blue.svg">
  <img alt="C11" src="https://img.shields.io/badge/C-C11-00599C.svg">
  <img alt="Platforms" src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20BSD-lightgrey.svg">
  <img alt="Status" src="https://img.shields.io/badge/status-pre--1.0-c9a24b.svg">
</p>

---

Janus is a reverse proxy and gateway written in C. It follows NGINX's runtime
model (worker threads, polling accept loops, pooled memory and streaming
upstreams) and Caddy's configuration model (one canonical JSON document, a
Caddyfile-like adapter, and validation before anything is applied).

The request path rejects malformed or ambiguous input before it reaches a
handler, and the proxy streams upstream responses instead of buffering them.

## Why Janus

| Feature | What it does |
|---|---|
| Strict default | Rejects request smuggling patterns, bounds headers and bodies, requires `Host`, normalizes URIs, and blocks path traversal. |
| Streaming proxy | Parses and streams upstream responses with `Content-Length`, chunked or close-delimited framing. |
| Client keep-alive | Keeps the client connection reusable when a proxied response is self-delimited. |
| Safe framing | Strips hop-by-hop headers in both directions, including headers named by `Connection`. |
| Load balancing | Supports round-robin, weighted, random and client-IP hash selection, with upstream failover. |
| Upstream pooling | Reuses idle upstream connections and discards stale sockets before a request. |
| Upstream TLS | HTTPS backends with SNI, hostname verification and pooled TLS sessions. |
| Health checks | Passive failure ejection plus optional active HTTP probes, with idempotent retries. |
| Metrics | Prometheus-style counters on the admin listener (`/metrics`) plus `/healthz`. |
| Two config styles | Accepts a Caddyfile-like syntax or canonical JSON with fail-closed validation. |
| Cross-platform | Runs on Windows and POSIX with Clang or GCC, using shared listeners and a worker-thread runtime. |
| Explicit errors | Uses negative errno values, and every limit and timeout is declared. |

## Quick start

Requirements: Clang, GNU Make, and a C11 runtime. GCC is supported as a fallback.
Client TLS is optional and needs OpenSSL; build it with `make TLS=1`.

```sh
make
make test
make TLS=1                  # optional: OpenSSL client TLS termination

./build/debug/janus validate --config examples/Caddyfile
./build/debug/janus run      --config examples/Caddyfile
```

On Windows:

```powershell
.\build\debug\janus.exe run --config examples\Caddyfile
```

`janus run` starts the listeners and serves until `Ctrl+C` (or `SIGINT`/`SIGTERM`).
On POSIX, `SIGHUP` reloads the config file; an invalid reload keeps the running
config and logs the error.

## Configuration

Janus accepts a Caddyfile-like file or a JSON document. Both are validated into
the same internal model.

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
    reverse_proxy 127.0.0.1:9000 127.0.0.1:9001 {
        lb_policy round_robin
        lb_retries 2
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

### Canonical JSON

```json
{
  "workers": 2,
  "admin": { "listen": "127.0.0.1:2019" },
  "logging": { "level": "info", "format": "json" },
  "limits": {
    "max_request_line": 8192,
    "max_header_bytes": 16384,
    "max_body_bytes": 1048576
  },
  "timeouts": {
    "client_idle_ms": 30000,
    "upstream_connect_ms": 30000,
    "upstream_io_ms": 30000,
    "pool_idle_ms": 30000,
    "poll_interval_ms": 500
  },
  "proxy": {
    "backlog": 128,
    "max_idle_per_upstream": 16,
    "max_idle_total": 128,
    "max_upstream_header_bytes": 65536
  },
  "apps": {
    "http": {
      "servers": [
        {
          "listen": ["127.0.0.1:8080"],
          "tls": { "cert": "certs/site.pem", "key": "certs/site-key.pem" },
          "routes": [
            {
              "match": [{ "path": ["/api/*"] }],
              "handle": [
                {
                  "handler": "reverse_proxy",
                  "upstreams": [
                    { "address": "127.0.0.1:9000" },
                    {
                      "address": "127.0.0.1:9001",
                      "weight": 2,
                      "max_fails": 3,
                      "fail_timeout_ms": 10000
                    }
                  ],
                  "lb_policy": "round_robin",
                  "retries": 2,
                  "health_uri": "/healthz",
                  "health_interval_ms": 10000,
                  "health_timeout_ms": 2000
                }
              ]
            },
            {
              "handle": [{ "handler": "respond", "body": "janus is running", "status": 200 }]
            }
          ]
        }
      ]
    }
  }
}
```

`limits`, `timeouts` and `proxy` tune parser bounds, socket/pool deadlines and
listener/pool sizing. Every value shown above is also the built-in default.
Upstreams accept `"tls": true` for HTTPS, `"tls_verify": false` for synthetic
certificates, and `"tls_server_name"` when the certificate name differs from
the dialed host. In the Caddyfile, use `https://host:port` to enable upstream
TLS with verification. When an `admin` block is configured, `GET /metrics`
and `GET /healthz` are served on that listener; without `admin`, the admin
listener is disabled.

`max_fails` and `fail_timeout_ms` tune passive health per upstream. `retries`
allows retrying idempotent requests when an upstream fails before the client
response starts. `health_uri` enables active HTTP probes; `health_interval_ms`
and `health_timeout_ms` control their cadence and deadline. The `tls` block
enables TLS 1.2+ termination on that server's listeners; certificates are
loaded at startup. Upstream connections are still plaintext. Idle upstream
connections are reused automatically and are never shared across workers
without locking.

Use `janus adapt` to see the canonical JSON for any supported input:

```sh
janus adapt --config examples/Caddyfile
```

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

## How it works

```text
client
  │
  ▼
listener(s)  ──►  worker threads  ──►  strict HTTP/1.1 parser
                                          │
                                          ▼
                                      router (host/path/method)
                                          │
                          ┌───────────────┴───────────────┐
                          ▼                               ▼
                      respond                      reverse_proxy
                                                          │
                                                          ▼
                                                      upstreams
```

Each worker thread owns a listener poll loop and handles one connection at a
time. Request bodies are bounded and buffered; upstream responses stream back to
the client. `workers` sets the worker count; `0` uses the hardware concurrency,
capped at 32.

## Security model

- Strict parsing: duplicate `Host`/`Content-Length`/`Transfer-Encoding`,
  `CL+TE`, obs-fold, bare CR/LF, NUL and control bytes are rejected.
- Bounded resources: request line, header block, header count, body, chunk line
  and trailers all have explicit limits.
- Path safety: percent-decoding, dot-segment removal and root-escape rejection
  happen once, in one place.
- Response integrity: header names and values are validated before writing, and
  handlers cannot inject framing headers.
- Config validation: unknown fields, wrong types and empty collections are
  rejected before runtime state is built.
- TLS: optional listener termination with TLS 1.2+; certificates are verified
  as a matching pair before listeners start.
- Upstream hygiene: hop-by-hop fields and `Connection`-nominated headers are
  removed, and `X-Forwarded-*` values are rebuilt instead of trusted.

## Status

Implemented:

- Strict HTTP/1.1 request parsing, URI/host normalization, body decoding
- Safe response writer and canonical error pages
- JSON and Caddyfile-like configuration with validation and adaptation
- First-match router with host, path and method matchers
- Worker-thread runtime with shared listeners and signal shutdown
- Streaming reverse proxy with keep-alive, connection pooling, passive health,
  active HTTP health probes, idempotent retries, hop-by-hop filtering, failover
  and load-balancing selection
- Optional TLS 1.2+ client termination with OpenSSL (`make TLS=1`)
- POSIX `SIGHUP` config reload; invalid reloads keep the running config
- HTTPS upstreams with SNI/verification and pooled TLS connections
- Admin `/metrics` and `/healthz` endpoints

Planned next:

- HTTP/2, then HTTP/3/QUIC
- mTLS, SNI multi-certificate and automatic certificate management
- xDS-style discovery and async event-driven handling

## Development

Build, test, style and contribution details live in [CONTRIBUTING.md](CONTRIBUTING.md).
Release history and unreleased changes live in [CHANGELOG.md](CHANGELOG.md).
Tagged releases are built by `.github/workflows/release.yml` with TLS enabled.

## License

GNU General Public License v3.0. See [LICENSE](LICENSE).
