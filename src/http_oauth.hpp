#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace gearup::oauth {

struct OAuthUrls {
    std::string token;
    std::string area;
    std::map<std::string, std::string> provider_urls;  // e.g. google, steam, discord, vk, facebook, twitter
};

struct OAuthStatus {
    bool completed = false;
    int http_code = 0;
    int api_code = 0;
    std::string mobile;
    std::string mcode;
    std::string raw_body;
};

struct EmailAuthResult {
    bool ok = false;
    int api_code = 0;
    std::string mobile;
    std::string mcode;
    std::string message;
};

// Calls GET https://win.booster.gearupportal.com/login/social/url/ with GearUP-Booster: 1.
std::optional<OAuthUrls> fetch_oauth_urls(std::string* err = nullptr);

// Polls GET https://win.booster.gearupportal.com/login/social/status/?token=<token>.
std::optional<OAuthStatus> poll_oauth_status(std::string_view token, std::string* err = nullptr);

// Email login endpoints (/userinfo/email/send/ and /userinfo/email/authcode/).
bool send_email_code(std::string_view email, std::string* err = nullptr);
EmailAuthResult verify_email_code(std::string_view email, std::string_view code, std::string* err = nullptr);

}  // namespace gearup::oauth
