#include "vynx_http/http_request.h"

#include <string>
#include <string_view>

namespace vynx_http {

std::string http_request::request_line() const {
    std::string line;
    line.append(to_string(method));
    line.push_back(' ');
    line.append(uri);
    line.append(" HTTP/1.1\r\n");
    return line;
}

byte_buffer http_request::serialize() const {
    // Reject URIs containing CR or LF (header injection prevention).
    if (uri.find('\r') != std::string::npos || uri.find('\n') != std::string::npos) {
        return byte_buffer();
    }

    byte_buffer buf;
    const auto write_text = [&buf](std::string_view text) {
        buf.write(reinterpret_cast<const std::byte*>(text.data()), text.size());
    };

    write_text(request_line());
    for (const auto& field : headers.fields()) {
        write_text(field.name);
        write_text(": ");
        write_text(field.value);
        write_text("\r\n");
    }
    write_text("\r\n");

    if (body.size() > 0) {
        buf.write(body);
    }

    return buf;
}

}  // namespace vynx_http
