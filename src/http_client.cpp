#include "vynx_http/http_client.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <memory>

#include "http_redirect.h"
#include "vynx_http/http_parser.h"
#include "vynx_http/logger.h"
#include "vynx_http/tls_context.h"

namespace vynx_http {

// ── http_client ───────────────────────────────────────────────────────

http_client::http_client(event_loop& loop, http_client_config config) :
    loop_(loop), state_(std::make_shared<state>(std::move(config))) {}

http_client::~http_client() {
    state_->closed_ = true;
}

// ── URL parsing ───────────────────────────────────────────────────────

result<http_client::parsed_url> http_client::state::parse_url(std::string_view url) const {
    parsed_url result_url;

    // Must start with "http://" or "https://".
    constexpr std::string_view http_prefix = "http://";
    constexpr std::string_view https_prefix = "https://";

    if (url.size() >= https_prefix.size() && url.substr(0, https_prefix.size()) == https_prefix) {
        url.remove_prefix(https_prefix.size());
        result_url.scheme = "https";
        result_url.port = 443;
    } else if (url.size() >= http_prefix.size() &&
               url.substr(0, http_prefix.size()) == http_prefix) {
        url.remove_prefix(http_prefix.size());
        result_url.scheme = "http";
        result_url.port = 80;
    } else {
        return make_error<parsed_url>(error_code::invalid_argument);
    }

    // Fragments stay local, including on URLs received in Location.
    url = url.substr(0, url.find('#'));
    auto path_pos = url.find_first_of("/?");
    std::string_view host_port;
    if (path_pos == std::string_view::npos) {
        host_port = url;
        result_url.path = "/";
    } else {
        host_port = url.substr(0, path_pos);
        if (url[path_pos] == '?') {
            result_url.path = "/";
        }
        result_url.path.append(url.substr(path_pos));
    }

    if (host_port.empty() || host_port.find('@') != std::string_view::npos) {
        return make_error<parsed_url>(error_code::invalid_argument);
    }

    // Check for IPv6 address [...].
    if (host_port[0] == '[') {
        auto close_bracket = host_port.find(']');
        if (close_bracket == std::string_view::npos) {
            return make_error<parsed_url>(error_code::invalid_argument);
        }
        result_url.host = std::string(host_port.substr(1, close_bracket - 1));
        // After ']' we might have ':port'.
        if (close_bracket + 1 < host_port.size()) {
            if (host_port[close_bracket + 1] != ':') {
                return make_error<parsed_url>(error_code::invalid_argument);
            }
            auto port_str = host_port.substr(close_bracket + 2);
            if (port_str.empty()) {
                return make_error<parsed_url>(error_code::invalid_argument);
            }
            uint16_t port_val = 0;
            auto [ptr, ec] =
                std::from_chars(port_str.data(), port_str.data() + port_str.size(), port_val);
            if (ec != std::errc{} || ptr != port_str.data() + port_str.size() ||
                port_val == 0) {
                return make_error<parsed_url>(error_code::invalid_argument);
            }
            result_url.port = port_val;
        }
    } else {
        // Regular host or host:port.
        auto colon_pos = host_port.find(':');
        if (colon_pos == std::string_view::npos) {
            result_url.host = std::string(host_port);
            // Keep the default port set above (80 for http, 443 for https).
        } else {
            result_url.host = std::string(host_port.substr(0, colon_pos));
            auto port_str = host_port.substr(colon_pos + 1);
            if (port_str.empty()) {
                return make_error<parsed_url>(error_code::invalid_argument);
            }
            uint16_t port_val = 0;
            auto [ptr, ec] =
                std::from_chars(port_str.data(), port_str.data() + port_str.size(), port_val);
            if (ec != std::errc{} || ptr != port_str.data() + port_str.size() ||
                port_val == 0) {
                return make_error<parsed_url>(error_code::invalid_argument);
            }
            result_url.port = port_val;
        }
    }

    if (result_url.host.empty()) {
        return make_error<parsed_url>(error_code::invalid_argument);
    }

    return make_result(std::move(result_url));
}

// ── defaults ──────────────────────────────────────────────────────────

static std::string authority(const http_request& req) {
    std::string value = req.host.find(':') == std::string::npos ? req.host : "[" + req.host + "]";
    if (req.port != (req.scheme == "https" ? 443 : 80)) {
        value += ":" + std::to_string(req.port);
    }
    return value;
}

void http_client::state::apply_defaults(http_request& req) const {
    // Fill in host/port from config if not set.
    if (req.host.empty() && !config_.default_host.empty()) {
        req.host = config_.default_host;
    }
    if (req.port == 0) {
        req.port = config_.default_port;
    }

    if (req.scheme.empty()) {
        req.scheme = req.port == 443 ? "https" : "http";
    }
    if (!req.headers.contains("Host")) {
        req.headers.set("Host", authority(req));
    }

    // Connection header.
    if (!req.headers.contains("Connection")) {
        req.headers.set("Connection", config_.keep_alive ? "keep-alive" : "close");
    }

    // Content-Length for non-empty body.
    if (req.body.size() > 0 && !req.headers.contains("Content-Length")) {
        req.headers.set("Content-Length", std::to_string(req.body.size()));
    }

    // User-Agent.
    if (!req.headers.contains("User-Agent")) {
        req.headers.set("User-Agent", "vynx_http/0.1");
    }

    // Accept.
    if (!req.headers.contains("Accept")) {
        req.headers.set("Accept", "*/*");
    }
}

// ── execute ───────────────────────────────────────────────────────────

result<http_response> http_client::execute(http_request req) {
    // A redirect callback can destroy the client before the request finishes.
    auto client = state_;
    return client->do_execute(std::move(req));
}

result<http_response> http_client::execute(http_method method,
                                           std::string_view url,
                                           const http_headers& headers,
                                           byte_buffer body) {
    auto parsed = state_->parse_url(url);
    if (parsed.has_error()) {
        return result<http_response>(parsed.error());
    }

    http_request req;
    req.method = method;
    req.uri = std::move(parsed.value().path);
    req.host = std::move(parsed.value().host);
    req.scheme = std::move(parsed.value().scheme);
    req.port = parsed.value().port;
    req.headers = headers;
    req.body = std::move(body);

    return execute(std::move(req));
}

void http_client::execute_async(http_request req,
                                std::function<void(result<http_response>)> callback) {
    // The loop needs a copyable task, but the request owns a move-only body.
    struct async_payload {
        std::weak_ptr<state> owner;
        http_request request;
        std::function<void(result<http_response>)> cb;

        result<http_response> run() {
            auto client = owner.lock();
            if (!client || client->closed_) {
                return make_error<http_response>(error_code::operation_cancelled);
            }
            return client->do_execute(std::move(request));
        }
    };
    auto payload =
        std::make_shared<async_payload>(async_payload{state_, std::move(req), std::move(callback)});
    loop_.post([payload]() { payload->cb(payload->run()); });
}

// ── TLS helpers ───────────────────────────────────────────────────────

result<void> http_client::state::ensure_tls_context() {
    if (tls_ctx_)
        return make_result();
    auto ctx_result = ssl_ctx_wrapper::create(config_.tls);
    if (ctx_result.has_error()) {
        return result<void>(ctx_result.error());
    }
    tls_ctx_ = std::make_unique<ssl_ctx_wrapper>(std::move(ctx_result.value()));
    return make_result();
}

// ── idle connection cleanup ───────────────────────────────────────────

void http_client::state::cleanup_idle() {
    auto now = std::chrono::steady_clock::now();
    for (auto it = connections_.begin(); it != connections_.end();) {
        if (now - it->second.last_active > config_.idle_timeout) {
            if (it->second.socket.valid()) {
                it->second.socket.close();
            }
            it = connections_.erase(it);
        } else {
            ++it;
        }
    }
}

bool http_client::state::is_idle(const pool_entry& entry) const {
    return std::chrono::steady_clock::now() - entry.last_active > config_.idle_timeout;
}

// ── do_execute (core request logic) ───────────────────────────────────

result<http_response> http_client::state::do_execute(http_request req) {
    return do_execute(std::move(req), config_.max_redirects);
}

result<http_response> http_client::state::do_execute(http_request req,
                                                     uint32_t remaining_redirects) {
    apply_defaults(req);

    // Clean up idle connections before looking up the pool.
    cleanup_idle();

    const auto& scheme = req.scheme;
    if (scheme != "http" && scheme != "https") {
        return make_error<http_response>(error_code::invalid_argument);
    }
    bool is_tls = (scheme == "https");

    // Build connection pool key with scheme.
    std::string pool_key = scheme + "://" + req.host + ":" + std::to_string(req.port);

    // Get or create connection.
    auto it = connections_.find(pool_key);
    pool_entry* entry_ptr = nullptr;

    if (it != connections_.end() && it->second.socket.valid() &&
        it->second.socket.state() == socket_state::connected) {
        entry_ptr = &it->second;
    } else {
        // Remove stale entry if present.
        if (it != connections_.end()) {
            it->second.socket.close();
            connections_.erase(it);
        }

        auto create_success = tcp_socket::create();
        if (create_success.has_error()) {
            return result<http_response>(create_success.error());
        }

        auto new_sock = std::move(create_success.value());

        // Apply socket options.
        socket_options opts;
        opts.keep_alive = config_.keep_alive;
        opts.no_delay = true;
        opts.connect_timeout = config_.connect_timeout;
        opts.read_timeout = config_.read_timeout;
        opts.write_timeout = config_.write_timeout;
        new_sock.set_options(opts);

        auto connect_success = new_sock.connect(req.host, req.port);
        if (connect_success.has_error()) {
            return result<http_response>(connect_success.error());
        }

        pool_entry new_entry(std::move(new_sock));
        new_entry.is_tls = is_tls;

        // For HTTPS: create TLS context and perform handshake.
        if (is_tls) {
            auto tls_ctx_result = ensure_tls_context();
            if (tls_ctx_result.has_error()) {
                return result<http_response>(tls_ctx_result.error());
            }

            auto tls_result = tls_context::create(*tls_ctx_, new_entry.socket.fd(), req.host);
            if (tls_result.has_error()) {
                return result<http_response>(tls_result.error());
            }

            new_entry.tls.emplace(std::move(tls_result.value()));

            auto handshake_result = new_entry.tls->handshake();
            if (handshake_result.has_error()) {
                return result<http_response>(handshake_result.error());
            }

            new_entry.tls_handshake_done = true;
        }

        new_entry.last_active = std::chrono::steady_clock::now();

        auto insert_result = connections_.emplace(pool_key, std::move(new_entry));
        entry_ptr = &insert_result.first->second;
    }

    // Rebuild for each hop using the connection that will carry the request.
    auto cookie_header = cookies_.build_cookie_header(
        req.host, req.uri, entry_ptr->is_tls && entry_ptr->tls_handshake_done);
    if (!cookie_header.empty()) {
        req.headers.set("Cookie", std::move(cookie_header));
    }

    // Send and receive.
    auto response_result = send_and_receive(*entry_ptr, req);
    if (response_result.has_error()) {
        // Remove broken connection from pool.
        connections_.erase(pool_key);
        return response_result;
    }

    auto response = std::move(response_result.value());

    // Update last_active on successful round-trip.
    entry_ptr->last_active = std::chrono::steady_clock::now();

    // Parse Set-Cookie headers.
    for (const auto& field : response.headers.fields()) {
        if (field.name.size() == 10) {  // "Set-Cookie"
            bool match = true;
            static constexpr const char* set_cookie = "Set-Cookie";
            for (std::size_t i = 0; i < 10; ++i) {
                if (std::tolower(static_cast<unsigned char>(field.name[i])) !=
                    std::tolower(static_cast<unsigned char>(set_cookie[i]))) {
                    match = false;
                    break;
                }
            }
            if (match) {
                cookies_.set_cookie(field.value, req.host, req.uri);
            }
        }
    }

    if (!response.headers.connection_keep_alive() || !config_.keep_alive) {
        connections_.erase(pool_key);
    }

    const auto status = response.status_code;
    if (config_.follow_redirects && remaining_redirects > 0 &&
        (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
        auto location = response.headers.get("Location");
        if (!location) {
            return make_result(std::move(response));
        }

        std::string target_url;
        if (location->starts_with("http://") || location->starts_with("https://")) {
            target_url = *location;
        } else if (location->starts_with("//")) {
            target_url = scheme + ":";
            target_url += *location;
        } else if (location->starts_with('/')) {
            target_url = scheme + "://" + authority(req);
            target_url += *location;
        } else {
            return make_result(std::move(response));
        }

        auto parsed = parse_url(target_url);
        if (parsed.has_error()) {
            return result<http_response>(parsed.error());
        }

        http_request next;
        next.uri = std::move(parsed.value().path);
        next.host = std::move(parsed.value().host);
        next.scheme = std::move(parsed.value().scheme);
        next.port = parsed.value().port;
        std::string from_url;
        if (redirect_cb_) {
            from_url = scheme + "://" + authority(req) + req.uri;
        }
        if (!detail::prepare_redirect(std::move(req), next, status)) {
            return make_result(std::move(response));
        }

        if (redirect_cb_) {
            redirect_cb_(from_url, target_url, status);
        }
        return do_execute(std::move(next), remaining_redirects - 1);
    }

    return make_result(std::move(response));
}

// ── send_and_receive ──────────────────────────────────────────────────

result<http_response> http_client::state::send_and_receive(pool_entry& entry,
                                                           const http_request& req) {
    auto send_status = send_request(entry, req);
    if (send_status.has_error()) {
        return result<http_response>(send_status.error());
    }

    return receive_response(entry);
}

// ── send_request ──────────────────────────────────────────────────────

result<void> http_client::state::send_request(pool_entry& entry, const http_request& req) {
    byte_buffer serialized = req.serialize();

    std::size_t total_sent = 0;
    std::size_t remaining = serialized.size();

    while (remaining > 0) {
        byte_span chunk(serialized.read_ptr() + total_sent, remaining);

        auto send_status = (entry.is_tls && entry.tls_handshake_done) ? entry.tls->write(chunk)
                                                                      : entry.socket.send(chunk);

        if (send_status.has_error()) {
            return result<void>(send_status.error());
        }

        std::size_t bytes_sent = send_status.value();
        if (bytes_sent == 0) {
            // Socket would block — in a blocking context this is unexpected.
            return make_error(error_code::operation_timeout);
        }

        total_sent += bytes_sent;
        remaining -= bytes_sent;
    }

    return make_result();
}

// ── receive_response ──────────────────────────────────────────────────

result<http_response> http_client::state::receive_response(pool_entry& entry) {
    http_parser parser;
    constexpr std::size_t recv_buf_size = 8192;
    byte_buffer recv_buf(recv_buf_size);

    while (parser.state() != parser_state::complete && parser.state() != parser_state::error) {
        byte_span chunk(recv_buf.write_ptr(), recv_buf.available());

        auto recv_status = (entry.is_tls && entry.tls_handshake_done) ? entry.tls->read(chunk)
                                                                      : entry.socket.receive(chunk);

        if (recv_status.has_error()) {
            // Connection reset or similar — may still have partial data.
            if (parser.state() == parser_state::complete) {
                break;
            }
            return result<http_response>(recv_status.error());
        }

        std::size_t bytes_received = recv_status.value();
        if (bytes_received == 0) {
            // Connection closed by peer.
            if (parser.state() == parser_state::complete) {
                break;
            }
            return make_error<http_response>(error_code::http_parse_error);
        }

        recv_buf.advance_write(bytes_received);

        auto feed_status = parser.feed(byte_span(recv_buf.read_ptr(), recv_buf.size()));
        if (feed_status.has_error()) {
            return make_error<http_response>(feed_status.error());
        }

        // Reset recv buffer for next read (parser copies data internally).
        recv_buf.clear();
    }

    if (parser.state() == parser_state::error) {
        return make_error<http_response>(error_code::http_parse_error);
    }

    if (parser.state() != parser_state::complete) {
        return make_error<http_response>(error_code::http_parse_error);
    }

    return make_result(parser.release_response());
}

// ── convenience methods ───────────────────────────────────────────────

result<http_response> http_client::get(std::string_view url, const http_headers& headers) {
    return execute(http_method::get, url, headers, byte_buffer());
}

result<http_response> http_client::post(std::string_view url,
                                        byte_buffer body,
                                        std::string_view content_type,
                                        const http_headers& headers) {
    http_headers hdrs = headers;
    if (!hdrs.contains("Content-Type")) {
        hdrs.set("Content-Type", std::string(content_type));
    }
    return execute(http_method::post, url, hdrs, std::move(body));
}

result<http_response> http_client::put(std::string_view url,
                                       byte_buffer body,
                                       std::string_view content_type,
                                       const http_headers& headers) {
    http_headers hdrs = headers;
    if (!hdrs.contains("Content-Type")) {
        hdrs.set("Content-Type", std::string(content_type));
    }
    return execute(http_method::put, url, hdrs, std::move(body));
}

result<http_response> http_client::patch(std::string_view url,
                                         byte_buffer body,
                                         std::string_view content_type,
                                         const http_headers& headers) {
    http_headers hdrs = headers;
    if (!hdrs.contains("Content-Type")) {
        hdrs.set("Content-Type", std::string(content_type));
    }
    return execute(http_method::patch, url, hdrs, std::move(body));
}

result<http_response> http_client::del(std::string_view url, const http_headers& headers) {
    return execute(http_method::del, url, headers, byte_buffer());
}

result<http_response> http_client::head(std::string_view url, const http_headers& headers) {
    return execute(http_method::head, url, headers, byte_buffer());
}

result<http_response> http_client::options(std::string_view url, const http_headers& headers) {
    return execute(http_method::options, url, headers, byte_buffer());
}

void http_client::on_redirect(redirect_callback cb) {
    state_->redirect_cb_ = std::move(cb);
}

}  // namespace vynx_http
