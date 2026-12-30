<p align="center">
  <img src="docs/logo.svg" width="420" alt="vynx_http">
</p>

<br>

<p align="center">
  <em>High-performance C++ HTTP/1.1 + TLS client</em>
</p>

<br>

<p align="center">
  <a href="https://github.com/mra1k3r0/vynx_http/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/mra1k3r0/vynx_http/ci.yml?branch=master&label=CI&style=for-the-badge" alt="CI"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-20-blue?logo=cplusplus&style=for-the-badge" alt="C++20">
  <img src="https://img.shields.io/badge/OpenSSL-4.0.0-green?style=for-the-badge" alt="OpenSSL">
  <img src="https://img.shields.io/badge/license-MIT-gray?style=for-the-badge" alt="MIT">
</p>

<br>

> [!WARNING]
> **Work in progress**
>
> This library is under active development and **not yet production-ready**. APIs may change without notice.

<br>

---

vynx_http implements HTTP/1.1 in C++20 and uses OpenSSL for HTTPS. Each client
maintains its own connection pool and cookie jar.

### &gt; Quickstart

```cpp
#include <vynx_http/http_client.h>

#include <cstdio>

using namespace vynx_http;

int main() {
    auto loop = event_loop::create();
    if (loop.has_error())
        return 1;

    http_client client(*loop.value());
    auto res = client.get("https://httpbin.org/get");
    if (res.has_error())
        return 1;

    std::printf("status: %d\n", res.value().status_code);
    return res.value().is_success() ? 0 : 1;
}
```

### &gt; Authenticated requests

Pass a token from your application in the request headers. The application
handles token storage and renewal.

```cpp
http_headers headers;
headers.set("Authorization", "Bearer " + token);
auto res = client.get("https://api.example.com/me", headers);
```

A parsed `401` or `403` still makes `res.ok()` true. Check
`res.value().status_code` for the server's decision or
`res.value().is_success()` for any 2xx response.

The client keeps authorization headers on redirects within the same scheme,
host and port. Across origins it copies only `Accept`, `Accept-Encoding` and
`Accept-Language`. It returns the redirect response if following it would
switch from HTTPS to HTTP or replay a request body on another origin.

Each client keeps cookies in memory. It selects them again on each redirect
by host, path, expiry and transport. A `Secure` cookie requires HTTPS.
Cookies can apply across ports on the same host. The jar does not consult
a public suffix list. Use separate clients for unrelated sessions and call
`client.cookies().clear()` to discard the stored cookies.

### &gt; Queued requests

`execute_async` queues work on the event loop. Network I/O still blocks the
loop while the request runs. If you destroy the client before dispatch, the
callback receives `error_code::operation_cancelled` when the loop processes
the request. Keep the loop alive to receive pending callbacks.

<br>

### &gt; Build

```
requires: c++20 · mingw g++ 15.2.0 · openssl 4.0.0
```

```bash
mkdir build && cd build
cmake .. -G "MinGW Makefiles"
cmake --build .
```

<br>

---

### License

Released under the <a href="https://github.com/mra1k3r0/vynx_http/blob/master/LICENSE"><strong>MIT License</strong></a>. Free to use, modify, and distribute.
