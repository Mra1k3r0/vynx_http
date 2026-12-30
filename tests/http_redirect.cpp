#include <gtest/gtest.h>
#include <vynx_http/http_client.h>

#include "http_redirect.h"

using namespace vynx_http;

namespace {

http_request request_for(std::string host, uint16_t port, std::string scheme = "https") {
    http_request req;
    req.scheme = std::move(scheme);
    req.host = std::move(host);
    req.port = port;
    req.uri = "/";
    return req;
}

http_request authenticated_request() {
    auto req = request_for("api.example.test", 443);
    req.headers.set("Host", req.host);
    req.headers.set("Accept", "application/json");
    req.headers.set("aUtHoRiZaTiOn", "Bearer test");
    req.headers.set("Proxy-Authorization", "Basic test");
    req.headers.set("X-Api-Key", "test");
    req.headers.set("X-Custom-Token", "test");
    req.headers.set("cOoKiE", "session=test");
    return req;
}

TEST(RedirectTest, SameOriginKeepsCredentialsAndRebuildsRequestHeaders) {
    auto next = request_for("API.example.test", 443);
    ASSERT_TRUE(detail::prepare_redirect(authenticated_request(), next, 302));
    EXPECT_EQ(next.headers.get("Authorization"), "Bearer test");
    EXPECT_EQ(next.headers.get("X-Api-Key"), "test");
    EXPECT_FALSE(next.headers.contains("Cookie"));
    EXPECT_FALSE(next.headers.contains("Host"));
}

TEST(RedirectTest, ChangingHostOrPortOnlyForwardsNegotiationHeaders) {
    for (bool change_host : {true, false}) {
        auto next = change_host ? request_for("other.example.test", 443)
                                : request_for("api.example.test", 8443);
        ASSERT_TRUE(detail::prepare_redirect(authenticated_request(), next, 302));
        EXPECT_EQ(next.headers.size(), 1u);
        EXPECT_EQ(next.headers.get("Accept"), "application/json");
    }
}

TEST(RedirectTest, ChangingOnlySchemeDoesNotForwardCredentials) {
    auto from = authenticated_request();
    from.scheme = "http";
    auto next = request_for("api.example.test", 443);
    ASSERT_TRUE(detail::prepare_redirect(std::move(from), next, 301));
    EXPECT_EQ(next.headers.size(), 1u);
    EXPECT_EQ(next.headers.get("Accept"), "application/json");
}

TEST(RedirectTest, StopsBeforeDowngradingHttps) {
    auto next = request_for("api.example.test", 80, "http");
    EXPECT_FALSE(detail::prepare_redirect(authenticated_request(), next, 302));
}

TEST(RedirectTest, ReplaysRequestBodyOnlyOnSameOrigin) {
    for (uint16_t status : {307, 308}) {
        const auto post = [] {
            auto req = authenticated_request();
            req.method = http_method::post;
            req.body.write(reinterpret_cast<const std::byte*>("data"), 4);
            req.headers.set("Content-Length", "4");
            return req;
        };
        auto other = request_for("other.example.test", 443);
        EXPECT_FALSE(detail::prepare_redirect(post(), other, status));

        auto next = request_for("api.example.test", 443);
        ASSERT_TRUE(detail::prepare_redirect(post(), next, status));
        EXPECT_EQ(next.method, http_method::post);
        EXPECT_EQ(next.body.size(), 4u);
        EXPECT_FALSE(next.headers.contains("Content-Length"));
    }
}

TEST(RedirectTest, SeeOtherDropsBodyAndItsHeaders) {
    auto from = authenticated_request();
    from.method = http_method::post;
    from.body.write(reinterpret_cast<const std::byte*>("data"), 4);
    from.headers.set("Content-Type", "text/plain");
    from.headers.set("Content-Length", "4");
    auto next = request_for("api.example.test", 443);
    ASSERT_TRUE(detail::prepare_redirect(std::move(from), next, 303));
    EXPECT_EQ(next.method, http_method::get);
    EXPECT_TRUE(next.body.empty());
    EXPECT_FALSE(next.headers.contains("Content-Type"));
    EXPECT_FALSE(next.headers.contains("Content-Length"));
}

TEST(RedirectTest, RejectsAmbiguousAuthorityBeforeConnecting) {
    auto loop = event_loop::create();
    ASSERT_TRUE(loop.ok());
    http_client client(*loop.value());
    for (auto url : {"https://user@127.0.0.1/", "https://127.0.0.1:443extra/",
                     "https://[::1]:443extra/"}) {
        auto result = client.get(url);
        ASSERT_TRUE(result.has_error());
        EXPECT_EQ(result.error(), error_code::invalid_argument);
    }
}

}  // namespace
