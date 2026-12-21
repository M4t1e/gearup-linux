#include "http_oauth.hpp"

#include "json.hpp"
#include "proto.hpp"

#include <curl/curl.h>

#include <mutex>

namespace gearup::oauth {

namespace {

void ensure_curl_global() {
    static std::once_flag flag;
    std::call_once(flag, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

struct HttpResponse {
    long status = 0;
    std::string body;
};

std::optional<HttpResponse> http_request(const std::string& url,
                                         const std::optional<std::string>& post_fields,
                                         bool xhr_header,
                                         std::string* err) {
    ensure_curl_global();
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (err) *err = "curl_easy_init failed";
        return std::nullopt;
    }

    HttpResponse resp;
    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, std::string(proto::build_9240::kWebHeader).c_str());
    headers = curl_slist_append(headers, "Accept: application/json");
    if (xhr_header) {
        headers = curl_slist_append(headers, "X-Requested-With: XMLHttpRequest");
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "GearUP-Booster/2.59.0");

    if (post_fields) {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields->c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(post_fields->size()));
    }

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        if (err) *err = std::string("HTTP request failed: ") + curl_easy_strerror(res);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return std::nullopt;
    }

    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return resp;
}

std::string url_encode(std::string_view input) {
    ensure_curl_global();
    CURL* curl = curl_easy_init();
    if (!curl) return std::string(input);
    char* esc = curl_easy_escape(curl, input.data(), static_cast<int>(input.size()));
    std::string out = esc ? std::string(esc) : std::string(input);
    if (esc) curl_free(esc);
    curl_easy_cleanup(curl);
    return out;
}

}  // namespace

std::optional<OAuthUrls> fetch_oauth_urls(std::string* err) {
    std::string url = std::string(proto::build_9240::kWebBaseUrl) + "/login/social/url/";
    auto resp = http_request(url, std::nullopt, false, err);
    if (!resp) return std::nullopt;
    if (resp->status != 200) {
        if (err) *err = "HTTP " + std::to_string(resp->status) + ": " + resp->body;
        return std::nullopt;
    }

    std::string jerr;
    auto root = JsonValue::parse(resp->body, &jerr);
    if (!root || !root->is_object()) {
        if (err) *err = "Failed to parse OAuth JSON: " + jerr;
        return std::nullopt;
    }
    const auto* data = root->find("data");
    if (!data || !data->is_object()) {
        if (err) *err = "Missing 'data' object in OAuth response: " + resp->body;
        return std::nullopt;
    }

    OAuthUrls out;
    if (const auto* tok = data->find("token")) out.token = tok->as_string();
    if (const auto* area = data->find("area")) out.area = area->as_string();

    const std::pair<const char*, const char*> providers[] = {
        {"google", "google_url"},
        {"steam", "steam_url"},
        {"discord", "discord_url"},
        {"vk", "vkontakte_url"},
        {"facebook", "facebook_url"},
        {"twitter", "twitter_url"},
    };
    for (const auto& [short_name, json_key] : providers) {
        if (const auto* u = data->find(json_key); u && u->is_string() && !u->as_string().empty()) {
            out.provider_urls[short_name] = u->as_string();
        }
    }

    if (out.token.empty()) {
        if (err) *err = "OAuth response missing token";
        return std::nullopt;
    }
    return out;
}

std::optional<OAuthStatus> poll_oauth_status(std::string_view token, std::string* err) {
    std::string url = std::string(proto::build_9240::kWebBaseUrl) +
                      "/login/social/status/?token=" + url_encode(token);
    auto resp = http_request(url, std::nullopt, false, err);
    if (!resp) return std::nullopt;

    OAuthStatus st;
    st.http_code = static_cast<int>(resp->status);
    st.raw_body = resp->body;

    auto root = JsonValue::parse(resp->body);
    if (!root || !root->is_object()) {
        return st;
    }
    if (const auto* code = root->find("code")) {
        st.api_code = static_cast<int>(code->as_int());
    }
    if (const auto* data = root->find("data"); data && data->is_object()) {
        if (const auto* m = data->find("mobile")) st.mobile = m->as_string();
        if (const auto* c = data->find("mcode")) st.mcode = c->as_string();
        if (!st.mobile.empty() && !st.mcode.empty()) {
            st.completed = true;
        }
    }
    return st;
}

bool send_email_code(std::string_view email, std::string* err) {
    std::string url = std::string(proto::build_9240::kWebBaseUrl) + "/userinfo/email/send/";
    std::string body = "email=" + url_encode(email) + "&type=2";
    auto resp = http_request(url, body, true, err);
    if (!resp) return false;
    auto root = JsonValue::parse(resp->body);
    if (!root || !root->is_object()) {
        if (err) *err = "Invalid JSON response: " + resp->body;
        return false;
    }
    int code = root->find("code") ? static_cast<int>(root->find("code")->as_int()) : -1;
    if (code != 200 && code != 0) {
        if (err) *err = "Server rejected email code request (code=" + std::to_string(code) + "): " + resp->body;
        return false;
    }
    return true;
}

EmailAuthResult verify_email_code(std::string_view email, std::string_view code, std::string* err) {
    EmailAuthResult result;
    std::string url = std::string(proto::build_9240::kWebBaseUrl) + "/userinfo/email/authcode/";
    std::string body = "email=" + url_encode(email) + "&code=" + url_encode(code);
    auto resp = http_request(url, body, true, err);
    if (!resp) return result;

    auto root = JsonValue::parse(resp->body);
    if (!root || !root->is_object()) {
        result.message = resp->body;
        return result;
    }
    if (const auto* c = root->find("code")) result.api_code = static_cast<int>(c->as_int());
    if (const auto* msg = root->find("msg")) result.message = msg->as_string();
    if (const auto* data = root->find("data"); data && data->is_object()) {
        if (const auto* m = data->find("mobile")) result.mobile = m->as_string();
        if (const auto* mc = data->find("mcode")) result.mcode = mc->as_string();
        if (result.mobile.empty() && data->find("uid")) result.mobile = data->find("uid")->as_string();
    }
    result.ok = !result.mobile.empty() && !result.mcode.empty();
    return result;
}

}  // namespace gearup::oauth
