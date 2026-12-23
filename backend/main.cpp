#include "appraisal.hpp"
#include "runtime_paths.hpp"
#include "httplib.h"
#include <atomic>
#include <cctype>
#include <csignal>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

namespace {
using namespace appraisal;
using Request = httplib::Request;
using Response = httplib::Response;

void send(Response& res, const Json& body, int status = 200) {
    res.status = status;
    res.set_content(body.dump(), "application/json; charset=utf-8");
}
std::string requestId(Response& res) {
    static std::atomic<unsigned long> next{0};
    if (!res.has_header("X-Request-ID"))
        res.set_header("X-Request-ID", std::to_string(std::time(nullptr)) + "-" + std::to_string(getpid()) + "-" +
                                           std::to_string(++next));
    return res.get_header_value("X-Request-ID");
}
void fail(Response& res, const Error& error) {
    send(res, {{"error", {{"code", error.code}, {"message", error.what()}, {"requestId", requestId(res)}}}},
         error.status);
}
std::string http_origin(std::string host, int port) {
    if (host.find(':') != std::string::npos && host.front() != '[')
        host = '[' + host + ']';
    return "http://" + host + (port == 80 ? std::string() : ':' + std::to_string(port));
}

Json readBody(const Request& req) {
    auto type = req.get_header_value("Content-Type");
    type = trimInput(type.substr(0, type.find(';')));
    std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return std::tolower(c); });
    if (req.path != "/api/analyze") {
        if (type != "text/plain")
            throw Error(415, "UNSUPPORTED_MEDIA_TYPE", "该入口需要 text/plain 正文。");
        Json body = {{"assessmentType", req.matches[1].str()}, {"description", req.body}};
        for (auto key : {"injuryDate", "treatmentStatus"}) {
            if (req.has_param(key))
                body[key] = req.get_param_value(key);
        }
        return body;
    }
    if (type != "application/json")
        throw Error(415, "UNSUPPORTED_MEDIA_TYPE", "该入口需要 application/json 正文。");
    auto body = Json::parse(req.body, nullptr, false);
    if (body.is_discarded())
        throw Error(400, "INVALID_JSON", "请求内容不是有效 JSON。");
    return body;
}

class Cache {
    struct Value {
        Json result;
        Clock::time_point expires;
    };
    struct Flight {
        std::promise<Json> promise;
        std::shared_future<Json> result = promise.get_future().share();
        std::atomic<unsigned> waiters{0};
    };
    std::mutex mutex;
    std::map<std::string, Value> values;
    std::map<std::string, std::shared_ptr<Flight>> active;
    size_t hits = 0, misses = 0;

    void expire() {
        for (auto it = values.begin(); it != values.end();) {
            if (it->second.expires <= Clock::now())
                it = values.erase(it);
            else
                ++it;
        }
    }

  public:
    Json stats() {
        std::lock_guard<std::mutex> lock(mutex);
        expire();
        return {{"entries", values.size()}, {"inFlight", active.size()}, {"hits", hits}, {"misses", misses}};
    }
    using Produce = std::function<Json(std::function<bool()>)>;
    Json run(const std::string& key, bool force, const Request& req, Clock::time_point deadline, const Produce& produce) {
        checkDeadline(deadline);
        if (key.empty()) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++misses;
            }
            return produce(req.is_connection_closed);
        }
        std::shared_ptr<Flight> flight;
        bool leader = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            expire();
            auto hit = values.find(key);
            if (!force && hit != values.end()) {
                ++hits;
                return hit->second.result;
            }
            auto it = active.find(key);
            if (!force && it != active.end()) {
                ++hits;
                flight = it->second;
                ++flight->waiters;
            } else {
                ++misses;
                leader = true;
                flight = std::make_shared<Flight>();
                if (!force)
                    active[key] = flight;
            }
        }
        if (!leader) {
            struct Release {
                Flight& f;
                ~Release() { --f.waiters; }
            } release{*flight};
            while (flight->result.wait_until(std::min(deadline, Clock::now() + std::chrono::milliseconds(150))) !=
                   std::future_status::ready) {
                checkDeadline(deadline);
                if (req.is_connection_closed())
                    throw Error(499, "CLIENT_CANCELLED", "本次分析已取消。");
            }
            checkDeadline(deadline);
            return flight->result.get();
        }
        // Once its last caller leaves, a cancelled run must not capture a subsequent retry.
        auto retire = [&] {
            auto entry = active.find(key);
            if (entry != active.end() && entry->second == flight)
                active.erase(entry);
        };
        auto cancelled = [&] {
            if (!req.is_connection_closed())
                return false;
            std::lock_guard<std::mutex> lock(mutex);
            if (flight->waiters != 0)
                return false;
            retire();
            return true;
        };
        try {
            Json value = produce(cancelled);
            std::lock_guard<std::mutex> lock(mutex);
            if (!values.count(key) && values.size() >= 200) {
                auto oldest = std::min_element(values.begin(), values.end(), [](auto& a, auto& b) {
                    return a.second.expires < b.second.expires;
                });
                values.erase(oldest);
            }
            values[key] = {value, Clock::now() + std::chrono::minutes(15)};
            retire();
            flight->promise.set_value(std::move(value));
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex);
            retire();
            flight->promise.set_exception(std::current_exception());
        }
        return flight->result.get();
    }
};

void serve(const Config& config) {
    catalog("injury");
    catalog("disability");
    Cache cache;
    httplib::Server server;
    server.new_task_queue = [] { return new httplib::ThreadPool(8, 8, 32); };
    server.set_payload_max_length(50 * 1024 * 1024);
    server.set_read_timeout(30);
    server.set_default_headers({{"Cache-Control", "no-store"}});
    const auto web_root = webAssetsDirectory();
    const bool web_assets_available = !web_root.empty();
    if (web_assets_available &&
        (!server.set_mount_point("/assets", (web_root / "assets").u8string()) ||
         !server.set_mount_point("/analyst.lintsing.net", (web_root / "analyst.lintsing.net").u8string()) ||
         !server.set_mount_point("/appraise.lintsing.net", (web_root / "appraise.lintsing.net").u8string()))) {
        throw std::runtime_error("无法挂载前端资源目录。");
    }
    const auto application_origin = http_origin(config.host, config.port);
    const auto localhost_origin = http_origin("localhost", config.port);
    std::set<std::string> allowed_origins = {application_origin, localhost_origin,
                                            "http://localhost:5300", "http://127.0.0.1:5300"};
    allowed_origins.insert("https://appraise.lintsing.net");
    allowed_origins.insert("https://analyst.lintsing.net");
    server.set_pre_routing_handler([&](const Request& req, Response& res) {
        requestId(res);
        auto origin = req.get_header_value("Origin");
        if (allowed_origins.count(origin)) {
            res.set_header("Access-Control-Allow-Origin", origin);
            res.set_header("Vary", "Origin");
            res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
            res.set_header("Access-Control-Allow-Headers", "Content-Type, X-Analysis-Cache-Scope");
            res.set_header("Access-Control-Expose-Headers", "X-Request-ID");
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });
    server.set_exception_handler([](const Request&, Response& res, std::exception_ptr ex) {
        try {
            std::rethrow_exception(ex);
        } catch (const Error& e) {
            fail(res, e);
        } catch (...) {
            fail(res, Error(500, "INTERNAL_ERROR", "评估服务异常。"));
        }
    });
    server.set_error_handler([](const Request&, Response& res) {
        if (!res.body.empty())
            return;
        int status = res.status;
        if (status == 413)
            fail(res, Error(413, "PAYLOAD_TOO_LARGE", "提交的材料超过大小限制。"));
        else if (status == 404)
            fail(res, Error(404, "NOT_FOUND", "未找到该业务接口。"));
        else
            fail(res, Error(status, "INVALID_REQUEST", "请求无效。"));
    });
    server.Options(R"(/api/.*)", [](const Request&, Response& res) { res.status = 204; });
    server.Get("/", [web_assets_available](const Request&, Response& res) {
        if (web_assets_available)
            res.set_redirect("/analyst.lintsing.net/");
        else
            res.set_content("Assessment API is Running!", "text/plain");
    });
    server.Get("/api/health/live",
               [](const Request&, Response& res) { send(res, {{"status", "ok"}, {"version", 2}}); });
    server.Get("/api/health/ready", [&](const Request& req, Response& res) {
        try {
            auto models = discover(config, req.is_connection_closed);
            send(res, {{"status", "ready"}, {"configuredModelsAvailable", true}, {"model", models.text}});
        } catch (const Error&) {
            send(res, {{"status", "unavailable"}, {"configuredModelsAvailable", false}}, 503);
        }
    });
    server.Get("/api/standards/([^/]+)",
               [](const Request& req, Response& res) { send(res, catalog(req.matches[1].str()).document); });
    server.Get("/api/cache/stats", [&](const Request& req, Response& res) {
        if (req.remote_addr != "127.0.0.1" && req.remote_addr != "::1")
            throw Error(404, "NOT_FOUND", "未找到该业务接口。");
        send(res, cache.stats());
    });
    std::atomic<int> active{0};
    auto analyze = [&](const Request& req, Response& res) {
        auto deadline = Clock::now() + std::chrono::milliseconds(config.timeoutMs);
        auto input = parseInput(readBody(req));
        auto models = discover(config, req.is_connection_closed, deadline);
        auto scope = req.get_header_value("X-Analysis-Cache-Scope");
        std::string key;
        if (!matches(scope, R"((?i)^[a-f0-9]{8}-[a-f0-9]{4}-[1-8][a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$)", 1)
                 .empty())
            key = sha256(
                Json::array({scope, models.text, models.vision, input.type, input.description,
                             input.date, input.treatment, input.images})
                    .dump());
        auto id = requestId(res);
        auto result = cache.run(key, input.force, req, deadline, [&](std::function<bool()> cancelled) {
            auto count = ++active;
            struct Release {
                std::atomic<int>& n;
                ~Release() { --n; }
            } release{active};
            if (count > 4)
                throw Error(429, "ANALYSIS_BUSY", "评估请求已满，请稍后重试。");
            Model model{config, models, deadline, std::move(cancelled)};
            return assess(input, catalog(input.type), model, id);
        });
        result["requestId"] = id;
        send(res, envelope(result));
    };
    server.Post("/api/analyze", analyze);
    server.Post("/api/analyze/(injury|disability)", analyze);
    std::cerr << "鉴定接口 http://" << config.host << ':' << config.port << "，模型 " << config.upstream << '\n';
    if (!server.listen(config.host, config.port))
        throw std::runtime_error("无法监听业务端口。");
}
} // namespace

int main() {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    try {
        serve(appraisal::Config::load());
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
