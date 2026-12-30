#include <gtest/gtest.h>
#include <vynx_http/http_client.h>

#include <memory>
#include <thread>

using namespace vynx_http;

namespace {

http_request unsupported_request() {
    http_request request;
    request.host = "127.0.0.1";
    request.scheme = "ftp";
    return request;
}

}  // namespace

TEST(HttpClientAsyncTest, DestructionBeforeDispatchCancelsOnceOnLoop) {
    auto created = event_loop::create();
    ASSERT_TRUE(created.ok());
    auto& loop = *created.value();
    const auto loop_thread = std::this_thread::get_id();
    int calls = 0;
    {
        http_client client(loop);
        client.execute_async(unsupported_request(), [&](result<http_response> response) {
            ++calls;
            EXPECT_EQ(std::this_thread::get_id(), loop_thread);
            ASSERT_TRUE(response.has_error());
            EXPECT_EQ(response.error(), error_code::operation_cancelled);
        });
    }

    EXPECT_EQ(calls, 0);
    ASSERT_TRUE(loop.run_once(0).ok());
    EXPECT_EQ(calls, 1);
    ASSERT_TRUE(loop.run_once(0).ok());
    EXPECT_EQ(calls, 1);
}

TEST(HttpClientAsyncTest, CompletionCanDestroyClientWithAnotherRequestQueued) {
    auto created = event_loop::create();
    ASSERT_TRUE(created.ok());
    auto& loop = *created.value();
    auto client = std::make_unique<http_client>(loop);
    int calls = 0;

    client->execute_async(unsupported_request(), [&](result<http_response> response) {
        EXPECT_EQ(++calls, 1);
        client.reset();
        ASSERT_TRUE(response.has_error());
        EXPECT_EQ(response.error(), error_code::invalid_argument);
    });
    ASSERT_NE(client, nullptr);
    client->execute_async(unsupported_request(), [&](result<http_response> response) {
        EXPECT_EQ(++calls, 2);
        ASSERT_TRUE(response.has_error());
        EXPECT_EQ(response.error(), error_code::operation_cancelled);
    });

    EXPECT_EQ(calls, 0);
    ASSERT_TRUE(loop.run_once(0).ok());
    EXPECT_EQ(calls, 2);
}

TEST(HttpClientAsyncTest, LoopDestructionReleasesPendingCallbackWithoutDispatch) {
    std::weak_ptr<int> pending;
    int calls = 0;
    {
        auto created = event_loop::create();
        ASSERT_TRUE(created.ok());
        http_client client(*created.value());
        auto marker = std::make_shared<int>();
        pending = marker;
        client.execute_async(unsupported_request(),
                             [marker, &calls](result<http_response>) { ++calls; });
        marker.reset();
        EXPECT_FALSE(pending.expired());
    }
    EXPECT_TRUE(pending.expired());
    EXPECT_EQ(calls, 0);
}
