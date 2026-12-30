#include <gtest/gtest.h>
#include <vynx_http/http_client.h>
#include <vynx_http/http_parser.h>

#include <chrono>
#include <string>

using namespace vynx_http;

// Helper to make a byte_span from a string literal.
static byte_span make_span(const char* s) {
    return byte_span(reinterpret_cast<const std::byte*>(s), std::strlen(s));
}

static byte_span make_span(const char* s, std::size_t len) {
    return byte_span(reinterpret_cast<const std::byte*>(s), len);
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — basic status line
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, SimpleGetResponse) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 5\r\n"
        "\r\n"
        "hello";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& resp = parser.response();
    EXPECT_EQ(resp.status_code, 200);
    EXPECT_EQ(resp.reason, "OK");
    EXPECT_TRUE(resp.is_success());
}

TEST(HttpParserTest, UnauthorizedResponsePreservesChallenge) {
    auto result = parse_response(make_span("HTTP/1.1 401 Unauthorized\r\n"
                                           "WWW-Authenticate: Bearer\r\n"
                                           "Content-Length: 0\r\n\r\n"));
    ASSERT_TRUE(result.ok());
    EXPECT_FALSE(result.value().is_success());
    EXPECT_EQ(result.value().status(), http_status::unauthorized);
    EXPECT_EQ(result.value().headers.get("WWW-Authenticate"), "Bearer");
}

TEST(HttpParserTest, StatusLineWithoutReason) {
    const char* raw =
        "HTTP/1.1 204\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().status_code, 204);
}

TEST(HttpParserTest, Http10Response) {
    const char* raw =
        "HTTP/1.0 200 OK\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().status_code, 200);
}

TEST(HttpParserTest, InvalidVersion) {
    const char* raw = "HTTP/2.0 200 OK\r\n";
    http_parser parser;
    (void)parser.feed(make_span(raw));
    EXPECT_EQ(parser.state(), parser_state::error);
}

TEST(HttpParserTest, MissingStatusCode) {
    const char* raw = "HTTP/1.1\r\n";
    http_parser parser;
    (void)parser.feed(make_span(raw));
    EXPECT_EQ(parser.state(), parser_state::error);
}

TEST(HttpParserTest, Status404) {
    const char* raw =
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().status_code, 404);
    EXPECT_EQ(parser.response().reason, "Not Found");
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — headers
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, HeadersParsed) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n"
        "X-Custom: value\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& headers = parser.response().headers;
    EXPECT_TRUE(headers.contains("Content-Type"));
    EXPECT_EQ(*headers.get("Content-Type"), "text/html");
    EXPECT_TRUE(headers.contains("X-Custom"));
    EXPECT_EQ(*headers.get("X-Custom"), "value");
}

TEST(HttpParserTest, HeaderWithColonInValue) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Location: http://example.com:8080/path\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());

    auto loc = parser.response().headers.get("Location");
    ASSERT_TRUE(loc.has_value());
    EXPECT_EQ(*loc, "http://example.com:8080/path");
}

TEST(HttpParserTest, HeaderWithLeadingWhitespace) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "X-Value:   indented value\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());

    auto val = parser.response().headers.get("X-Value");
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "indented value");
}

TEST(HttpParserTest, InvalidHeaderNoColon) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "BadHeader\r\n"
        "\r\n";

    http_parser parser;
    (void)parser.feed(make_span(raw));
    EXPECT_EQ(parser.state(), parser_state::error);
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — content-length body
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, ContentLengthBody) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 13\r\n"
        "\r\n"
        "Hello, World!";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& body = parser.response().body;
    EXPECT_EQ(body.size(), 13u);
    std::string body_str(reinterpret_cast<const char*>(body.data()), body.size());
    EXPECT_EQ(body_str, "Hello, World!");
}

TEST(HttpParserTest, ContentLengthZero) {
    const char* raw =
        "HTTP/1.1 204 No Content\r\n"
        "Content-Length: 0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().body.size(), 0u);
}

TEST(HttpParserTest, ContentLengthBodyLarge) {
    std::string body_data(10000, 'X');
    std::string raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 10000\r\n"
        "\r\n" +
        body_data;

    http_parser parser;
    auto result = parser.feed(make_span(raw.c_str()));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().body.size(), 10000u);
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — chunked transfer encoding
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, ChunkedBody) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "5\r\n"
        "Hello\r\n"
        "6\r\n"
        " World\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& body = parser.response().body;
    std::string body_str(reinterpret_cast<const char*>(body.data()), body.size());
    EXPECT_EQ(body_str, "Hello World");
}

TEST(HttpParserTest, ChunkedSingleChunk) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "d\r\n"
        "Hello, World!\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& body = parser.response().body;
    std::string body_str(reinterpret_cast<const char*>(body.data()), body.size());
    EXPECT_EQ(body_str, "Hello, World!");
}

TEST(HttpParserTest, ChunkedHexUppercase) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "A\r\n"
        "0123456789\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& body = parser.response().body;
    std::string body_str(reinterpret_cast<const char*>(body.data()), body.size());
    EXPECT_EQ(body_str, "0123456789");
}

TEST(HttpParserTest, ChunkedEmptyBody) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().body.size(), 0u);
}

TEST(HttpParserTest, ChunkedWithExtension) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "5;ext=value\r\n"
        "Hello\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    auto result = parser.feed(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    const auto& body = parser.response().body;
    std::string body_str(reinterpret_cast<const char*>(body.data()), body.size());
    EXPECT_EQ(body_str, "Hello");
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — incremental feeding
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, IncrementalFeed) {
    http_parser parser;

    // Feed status line
    auto r1 = parser.feed(make_span("HTTP/1.1 200 OK\r\n"));
    ASSERT_TRUE(r1.ok());
    EXPECT_EQ(parser.state(), parser_state::headers);

    // Feed headers
    auto r2 = parser.feed(make_span("Content-Length: 5\r\n\r\n"));
    ASSERT_TRUE(r2.ok());
    EXPECT_EQ(parser.state(), parser_state::body_raw);

    // Feed body
    auto r3 = parser.feed(make_span("hello"));
    ASSERT_TRUE(r3.ok());
    EXPECT_EQ(parser.state(), parser_state::complete);

    EXPECT_EQ(parser.response().body.size(), 5u);
}

TEST(HttpParserTest, ByteAtATime) {
    const char* raw = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc";
    http_parser parser;

    for (std::size_t i = 0; raw[i] != '\0'; ++i) {
        auto r = parser.feed(make_span(&raw[i], 1));
        ASSERT_TRUE(r.ok());
    }

    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().body.size(), 3u);
}

// ════════════════════════════════════════════════════════════════════════
// http_parser — reset
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, Reset) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 3\r\n"
        "\r\n"
        "abc";

    http_parser parser;
    parser.feed(make_span(raw));
    EXPECT_EQ(parser.state(), parser_state::complete);

    parser.reset();
    EXPECT_EQ(parser.state(), parser_state::status_line);
    EXPECT_EQ(parser.response().status_code, 0);
    EXPECT_TRUE(parser.response().headers.empty());
    EXPECT_EQ(parser.response().body.size(), 0u);

    // Parse again
    parser.feed(make_span(raw));
    EXPECT_EQ(parser.state(), parser_state::complete);
    EXPECT_EQ(parser.response().status_code, 200);
}

// ════════════════════════════════════════════════════════════════════════
// parse_response free function
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, ParseResponseFreeFunction) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 4\r\n"
        "\r\n"
        "test";

    auto result = parse_response(make_span(raw));
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.value().status_code, 200);
    EXPECT_EQ(result.value().body.size(), 4u);
}

TEST(HttpParserTest, ParseResponseIncomplete) {
    const char* raw = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhel";
    auto result = parse_response(make_span(raw));
    EXPECT_FALSE(result.ok());
}

// ════════════════════════════════════════════════════════════════════════
// http_response convenience
// ════════════════════════════════════════════════════════════════════════

TEST(HttpParserTest, ResponseIsChunked) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n";

    http_parser parser;
    parser.feed(make_span(raw));
    EXPECT_TRUE(parser.response().is_chunked());
}

TEST(HttpParserTest, ResponseContentLength) {
    const char* raw =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 42\r\n"
        "\r\n";

    http_parser parser;
    parser.feed(make_span(raw));
    auto cl = parser.response().content_length();
    ASSERT_TRUE(cl.has_value());
    EXPECT_EQ(*cl, 42u);
}

// ════════════════════════════════════════════════════════════════════════
// cookie_jar
// ════════════════════════════════════════════════════════════════════════

TEST(CookieJarTest, InitiallyEmpty) {
    cookie_jar jar;
    EXPECT_EQ(jar.size(), 0u);
}

TEST(CookieJarTest, SetCookieEntry) {
    cookie_jar jar;
    cookie_entry entry;
    entry.name = "session";
    entry.value = "abc123";
    entry.domain = "example.com";
    entry.path = "/";
    jar.set_cookie(entry);
    EXPECT_EQ(jar.size(), 1u);
}

TEST(CookieJarTest, SetCookieReplacesSameDomainPath) {
    cookie_jar jar;
    cookie_entry e1;
    e1.name = "session";
    e1.value = "old";
    e1.domain = "example.com";
    e1.path = "/";
    jar.set_cookie(e1);

    cookie_entry e2;
    e2.name = "session";
    e2.value = "new";
    e2.domain = "example.com";
    e2.path = "/";
    jar.set_cookie(e2);

    EXPECT_EQ(jar.size(), 1u);
    auto header = jar.build_cookie_header("example.com");
    EXPECT_EQ(header, "session=new");
}

TEST(CookieJarTest, BuildCookieHeaderMatchingDomain) {
    cookie_jar jar;
    cookie_entry entry;
    entry.name = "id";
    entry.value = "42";
    entry.domain = "example.com";
    entry.path = "/";
    jar.set_cookie(entry);

    EXPECT_EQ(jar.build_cookie_header("example.com"), "id=42");
    EXPECT_EQ(jar.build_cookie_header("sub.example.com"), "id=42");
    EXPECT_EQ(jar.build_cookie_header("other.com"), "");
}

TEST(CookieJarTest, BuildCookieHeaderMatchingPath) {
    cookie_jar jar;
    cookie_entry entry;
    entry.name = "id";
    entry.value = "42";
    entry.domain = "example.com";
    entry.path = "/api";
    jar.set_cookie(entry);

    EXPECT_EQ(jar.build_cookie_header("example.com", "/api"), "id=42");
    EXPECT_EQ(jar.build_cookie_header("example.com", "/api/sub"), "id=42");
    EXPECT_EQ(jar.build_cookie_header("example.com", "/other"), "");
}

TEST(CookieJarTest, BuildCookieHeaderMultiple) {
    cookie_jar jar;
    cookie_entry e1;
    e1.name = "a";
    e1.value = "1";
    e1.domain = "example.com";
    e1.path = "/";
    jar.set_cookie(e1);

    cookie_entry e2;
    e2.name = "b";
    e2.value = "2";
    e2.domain = "example.com";
    e2.path = "/";
    jar.set_cookie(e2);

    auto header = jar.build_cookie_header("example.com");
    // Order depends on insertion order.
    EXPECT_TRUE(header == "a=1; b=2" || header == "b=2; a=1");
}

TEST(CookieJarTest, SetCookieFromString) {
    cookie_jar jar;
    jar.set_cookie("session=abc123; Domain=example.com; Path=/; Secure", "example.com");
    EXPECT_EQ(jar.size(), 1u);

    EXPECT_TRUE(jar.build_cookie_header("example.com").empty());
    EXPECT_EQ(jar.build_cookie_header("example.com", "/", true), "session=abc123");
    jar.set_cookie("ordinary=1", "example.com");
    EXPECT_EQ(jar.build_cookie_header("example.com", "/", false), "ordinary=1");
}

TEST(CookieJarTest, SetCookieDefaultsDomain) {
    cookie_jar jar;
    jar.set_cookie("token=xyz", "myhost.com");
    EXPECT_EQ(jar.size(), 1u);

    auto header = jar.build_cookie_header("myhost.com");
    EXPECT_EQ(header, "token=xyz");
    EXPECT_TRUE(jar.build_cookie_header("sub.myhost.com").empty());
    EXPECT_EQ(jar.build_cookie_header("MYHOST.COM"), "token=xyz");
}

TEST(CookieJarTest, DomainMustMatchSourceAndDestination) {
    cookie_jar jar;
    jar.set_cookie("a=1; Domain=.EXAMPLE.com", "api.Example.com");
    jar.set_cookie("b=2; Domain=example.com", "notexample.com");
    jar.set_cookie("c=3; Domain=other.com", "example.com");
    jar.set_cookie("d=4; Domain=com", "example.com");
    jar.set_cookie("e=5; Domain=0.0.1", "127.0.0.1");
    EXPECT_EQ(jar.size(), 1u);
    EXPECT_EQ(jar.build_cookie_header("Example.com"), "a=1");
    EXPECT_EQ(jar.build_cookie_header("www.example.com"), "a=1");
    EXPECT_TRUE(jar.build_cookie_header("notexample.com").empty());
    EXPECT_TRUE(jar.build_cookie_header("other.com").empty());
}

TEST(CookieJarTest, DefaultPathUsesRequestDirectoryAndIgnoresQuery) {
    cookie_jar jar;
    jar.set_cookie("a=1", "example.com", "/api/login?next=/other/path");
    jar.set_cookie("b=2; Path=relative", "example.com", "/api/");
    EXPECT_EQ(jar.build_cookie_header("example.com", "/api?query"), "a=1; b=2");
    EXPECT_EQ(jar.build_cookie_header("example.com", "/api/users"), "a=1; b=2");
    EXPECT_TRUE(jar.build_cookie_header("example.com", "/apix").empty());
    EXPECT_TRUE(jar.build_cookie_header("example.com", "/?next=/api").empty());
}

TEST(CookieJarTest, MaxAgeOverridesExpiresInEitherOrder) {
    cookie_jar jar;
    jar.set_cookie("a=1; Max-Age=3600; Expires=Thu, 01 Jan 1970 00:00:00 GMT", "example.com");
    jar.set_cookie("b=2; Expires=Thu, 01 Jan 1970 00:00:00 GMT; max-age = 3600", "example.com");
    EXPECT_EQ(jar.build_cookie_header("example.com"), "a=1; b=2");
    jar.set_cookie("a=; Max-Age=0; Expires=Fri, 31 Dec 9999 23:59:59 GMT", "example.com");
    jar.set_cookie("b=; Expires=Fri, 31 Dec 9999 23:59:59 GMT; Max-Age=-1", "example.com");
    EXPECT_EQ(jar.size(), 0u);
}

TEST(CookieJarTest, ExpiresDeletesOnlyMatchingCookie) {
    cookie_jar jar;
    jar.set_cookie("id=first; Path=/api", "example.com");
    jar.set_cookie("id=second; Expires=Fri, 31 Dec 9999 23:59:59 GMT", "example.com");
    jar.set_cookie("id=; Path=/api; Expires=Thu, 01 Jan 1970 00:00:00 GMT", "EXAMPLE.COM");
    EXPECT_EQ(jar.size(), 1u);
    EXPECT_EQ(jar.build_cookie_header("example.com", "/api"), "id=second");
    jar.set_cookie("id=; Expires=Sunday, 06-Nov-94 08:49:37 GMT", "example.com");
    EXPECT_EQ(jar.size(), 0u);
}

TEST(CookieJarTest, InvalidExpiryIsIgnoredAndLargeAgesAreBounded) {
    cookie_jar jar;
    jar.set_cookie("a=1; Max-Age=1s; Expires=Thu, 01 Jan 1970 00:00:00 GMT", "example.com");
    jar.set_cookie("b=2; Max-Age=0x; Expires=Thu, 31 Feb 1970 00:00:00 GMT", "example.com");
    jar.set_cookie("c=3; Max-Age=999999999999999999999", "example.com");
    jar.set_cookie("d=4; Max-Age=-999999999999999999999", "example.com");
    EXPECT_EQ(jar.build_cookie_header("example.com"), "b=2; c=3");
}

TEST(CookieJarTest, ExpiredManualEntryRemovesCookie) {
    cookie_jar jar;
    cookie_entry entry{"id", "1", "example.com", "/", true};
    jar.set_cookie(entry);
    EXPECT_TRUE(jar.build_cookie_header("example.com").empty());
    EXPECT_EQ(jar.build_cookie_header("example.com", "/", true), "id=1");
    entry.has_expiry = true;
    entry.expires = std::chrono::system_clock::now() - std::chrono::seconds{1};
    jar.set_cookie(entry);
    EXPECT_EQ(jar.size(), 0u);
    EXPECT_TRUE(jar.build_cookie_header("example.com", "/", true).empty());
}

TEST(CookieJarTest, Clear) {
    cookie_jar jar;
    jar.set_cookie("a=1", "example.com");
    jar.set_cookie("b=2", "example.com");
    EXPECT_EQ(jar.size(), 2u);

    jar.clear();
    EXPECT_EQ(jar.size(), 0u);
}
