#pragma once

#include <algorithm>
#include <cctype>
#include <utility>

#include "vynx_http/http_request.h"

namespace vynx_http::detail {

// The caller resolves the destination first. Return false to leave the 3xx with the caller.
[[nodiscard]] inline bool prepare_redirect(http_request&& from, http_request& to, uint16_t status) {
    if (from.scheme == "https" && to.scheme != "https") {
        return false;
    }

    const bool same_origin =
        from.scheme == to.scheme && from.port == to.port &&
        std::equal(from.host.begin(), from.host.end(), to.host.begin(), to.host.end(),
                   [](unsigned char a, unsigned char b) {
                       return std::tolower(a) == std::tolower(b);
                   });

    const bool replay = status == 307 || status == 308;
    if (replay && !same_origin && !from.body.empty()) {
        return false;
    }

    to.method = (replay || from.method == http_method::head) ? from.method : http_method::get;
    if (!same_origin) {
        // Custom fields can carry credentials too. Only forward content negotiation.
        for (auto name : {"Accept", "Accept-Encoding", "Accept-Language"}) {
            if (auto value = from.headers.get(name)) {
                to.headers.add(name, std::string(*value));
            }
        }
        return true;
    }

    to.headers = std::move(from.headers);
    // Recompute these for the new URL, including cookies scoped to its path.
    to.headers.remove("Host");
    to.headers.remove("Cookie");
    to.headers.remove("Content-Length");
    if (replay) {
        to.body = std::move(from.body);
    } else {
        to.headers.remove("Content-Type");
        to.headers.remove("Content-Encoding");
        to.headers.remove("Transfer-Encoding");
    }
    return true;
}

}  // namespace vynx_http::detail
