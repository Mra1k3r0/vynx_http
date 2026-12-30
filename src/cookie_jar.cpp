#include "vynx_http/http_client.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace vynx_http {
namespace {

using clock_type = std::chrono::system_clock;
using time_point = clock_type::time_point;

std::string lowercase(std::string_view value) {
    std::string result(value);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    }
    return result;
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

std::string_view take_token(std::string_view& input, std::string_view delimiters) {
    const auto end = input.find_first_of(delimiters);
    const auto token = input.substr(0, end);
    input = end == std::string_view::npos ? std::string_view{} : input.substr(end + 1);
    return token;
}

bool domain_matches(std::string_view host, std::string_view domain, bool host_only) {
    if (host == domain)
        return true;
    // Only DNS names can share cookies with subdomains. Reject single-label parents.
    return !host_only && host.size() > domain.size() && host.ends_with(domain) &&
           host[host.size() - domain.size() - 1] == '.' &&
           domain.find('.') != std::string_view::npos && host.find(':') == std::string_view::npos &&
           domain.find_first_not_of("0123456789.") != std::string_view::npos;
}

std::string_view path_only(std::string_view target) {
    return target.starts_with('/') ? target.substr(0, target.find_first_of("?#")) : "/";
}

std::string_view default_path(std::string_view target) {
    const auto path = path_only(target);
    const auto slash = path.rfind('/');
    return slash == 0 ? "/" : path.substr(0, slash);
}

bool path_matches(std::string_view path, std::string_view scope) {
    return path.starts_with(scope) &&
           (path.size() == scope.size() || scope.ends_with('/') || path[scope.size()] == '/');
}

std::optional<time_point> parse_max_age(std::string_view value) {
    using namespace std::chrono;
    if (value.empty())
        return std::nullopt;
    seconds::rep age = 0;
    const auto end = value.data() + value.size();
    const auto [ptr, ec] = std::from_chars(value.data(), end, age);
    if (ptr != end || ec == std::errc::invalid_argument)
        return std::nullopt;
    if (value.front() == '-' || (ec == std::errc{} && age == 0))
        return time_point::min();

    const auto now = clock_type::now();
    const auto limit = floor<seconds>(time_point::max()) - ceil<seconds>(now);
    if (ec == std::errc::result_out_of_range || age > limit.count())
        return time_point::max();
    return now + seconds{age};
}

int date_number(std::string_view token, std::size_t max_digits = 2) {
    if (token.empty() || token.size() > max_digits || token.front() == '-')
        return -1;
    int number = 0;
    const auto end = token.data() + token.size();
    const auto [ptr, ec] = std::from_chars(token.data(), end, number);
    return ec == std::errc{} && ptr == end ? number : -1;
}

std::optional<time_point> parse_expires(std::string_view input) {
    using namespace std::chrono;
    // Scan cookie-date fields in any order, including the older HTTP date formats.
    constexpr std::string_view months[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                           "jul", "aug", "sep", "oct", "nov", "dec"};
    int day = -1, month = 0, year = -1;
    int hour = -1, minute = -1, second = -1;
    while (!input.empty()) {
        auto token = take_token(input, " \t,-/");
        if (token.empty())
            continue;
        if (hour < 0 && token.find(':') != std::string_view::npos) {
            hour = date_number(take_token(token, ":"));
            minute = date_number(take_token(token, ":"));
            second = date_number(token);
        } else if (const int n = date_number(token, 4); n >= 0) {
            if (day < 0 && token.size() <= 2)
                day = n;
            else if (year < 0 && token.size() >= 2)
                year = n;
        } else if (month == 0 && token.size() >= 3) {
            const auto name = lowercase(token.substr(0, 3));
            for (int i = 0; i < 12; ++i) {
                if (name == months[i])
                    month = i + 1;
            }
        }
    }
    if (year < 0 || day < 1 || hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 59)
        return std::nullopt;
    if (year < 100)
        year += year < 70 ? 2000 : 1900;
    const auto date = std::chrono::year{year} / month / day;
    if (year < 1601 || !date.ok())
        return std::nullopt;

    // Compare in whole seconds before converting to the clock's narrower range.
    const auto expiry = sys_days{date} + hours{hour} + minutes{minute} + seconds{second};
    if (expiry < ceil<seconds>(time_point::min()))
        return time_point::min();
    if (expiry > floor<seconds>(time_point::max()))
        return time_point::max();
    return expiry;
}

bool expired(const cookie_entry& cookie, time_point now) {
    return cookie.has_expiry && cookie.expires <= now;
}

}  // namespace

void cookie_jar::set_cookie(const cookie_entry& cookie) {
    auto entry = cookie;
    entry.domain = lowercase(cookie.domain);
    store(std::move(entry));
}

void cookie_jar::store(cookie_entry entry) {
    if (entry.domain.empty() || entry.name.empty() ||
        entry.name.find_first_of("\r\n;=") != std::string::npos ||
        entry.value.find_first_of("\r\n;") != std::string::npos)
        return;
    if (!entry.path.starts_with('/'))
        entry.path = "/";

    const auto now = clock_type::now();
    std::erase_if(cookies_, [now](const auto& c) { return expired(c, now); });
    const auto it = std::find_if(cookies_.begin(), cookies_.end(), [&](const auto& c) {
        return c.name == entry.name && c.domain == entry.domain && c.path == entry.path;
    });
    if (expired(entry, now)) {
        if (it != cookies_.end())
            cookies_.erase(it);
    } else if (it != cookies_.end()) {
        *it = std::move(entry);
    } else {
        cookies_.push_back(std::move(entry));
    }
}

void cookie_jar::set_cookie(std::string_view header_line,
                            std::string_view request_domain,
                            std::string_view request_path) {
    auto pair = take_token(header_line, ";");
    if (pair.find('=') == std::string_view::npos || request_domain.empty())
        return;

    cookie_entry entry;
    entry.name = trim(take_token(pair, "="));
    entry.value = trim(pair);
    entry.host_only = true;
    std::optional<time_point> max_age, expires;
    while (!header_line.empty()) {
        auto attribute = take_token(header_line, ";");
        const auto key = lowercase(trim(take_token(attribute, "=")));
        auto value = trim(attribute);
        if (key == "domain") {
            if (value.starts_with('.'))
                value.remove_prefix(1);
            entry.domain = lowercase(value);
            if (value.empty() || value.starts_with('.') || value.ends_with('.') ||
                !domain_matches(lowercase(request_domain), entry.domain, false))
                return;
            entry.host_only = false;
        } else if (key == "path") {
            entry.path = value;
        } else if (key == "secure") {
            entry.secure = true;
        } else if (key == "max-age") {
            if (auto age = parse_max_age(value))
                max_age = age;
        } else if (key == "expires") {
            if (auto date = parse_expires(value))
                expires = date;
        }
    }
    if (entry.host_only)
        entry.domain = lowercase(request_domain);
    if (!entry.path.starts_with('/'))
        entry.path = default_path(request_path);
    const auto expiry = max_age ? max_age : expires;
    if (expiry) {
        entry.has_expiry = true;
        entry.expires = *expiry;
    }
    store(std::move(entry));
}

std::string cookie_jar::build_cookie_header(std::string_view domain,
                                           std::string_view path,
                                           bool is_secure) const {
    if (cookies_.empty())
        return {};
    const auto host = lowercase(domain);
    const auto now = clock_type::now();
    path = path_only(path);
    std::string header;
    for (const auto& cookie : cookies_) {
        if ((cookie.secure && !is_secure) || expired(cookie, now) ||
            !domain_matches(host, cookie.domain, cookie.host_only) ||
            !path_matches(path, cookie.path))
            continue;

        if (!header.empty())
            header.append("; ");
        header.append(cookie.name);
        header.push_back('=');
        header.append(cookie.value);
    }
    return header;
}

void cookie_jar::clear() {
    cookies_.clear();
}

std::size_t cookie_jar::size() const noexcept {
    const auto now = clock_type::now();
    return std::count_if(cookies_.begin(), cookies_.end(),
                         [now](const auto& c) { return !expired(c, now); });
}

}  // namespace vynx_http
