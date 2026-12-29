#include "event_loop.h"
#include "http_server.h"
#include "logger.h"
#include "signal_handler.h"
#include <memory>
#include <iostream>
int main(int argc, char* args[]){

    SignalHandler signal_handler;

    Logger::SetLogFile("log.txt");
    Logger::SetInterval(3);
    Logger::SetLogLevel(LogLevel::kDebug);

    int port = 8888;
    std::string ip = "127.0.0.1";
    std::unique_ptr<EventLoop> loop = std::make_unique<EventLoop>();
    std::unique_ptr<HttpServer> server = std::make_unique<HttpServer>(loop.get(), ip.c_str(), port);

    // 压测用：预生成不同体积的固定正文，避免把构造成本算进业务开销
    static const std::string kBody1K(1024, 'a');
    static const std::string kBody16K(16 * 1024, 'b');
    static const std::string kBody64K(64 * 1024, 'c');

    // 具体业务注入
    server->AddRoute(HttpRequest::Method::kGet, "/", [](const HttpRequest& req, HttpResponse* resp){
        resp->set_status_code(HttpResponse::StatusCode::k200Ok);
        resp->add_header("Content-Type", "text/plain");
        resp->set_body("this is a test\n");
    });

    server->AddRoute(HttpRequest::Method::kPost, "/hello", [](const HttpRequest& req, HttpResponse* resp){
        resp->set_status_code(HttpResponse::StatusCode::k200Ok);
        resp->add_header("Content-Type", "text/plain");
        resp->set_body(req.body() + "\n"); // 一个简单的POST回显
    });

    server->AddRoute(HttpRequest::Method::kGet, "/1k", [](const HttpRequest& req, HttpResponse* resp){
        resp->set_status_code(HttpResponse::StatusCode::k200Ok);
        resp->add_header("Content-Type", "text/plain");
        resp->set_body(kBody1K);
    });

    server->AddRoute(HttpRequest::Method::kGet, "/16k", [](const HttpRequest& req, HttpResponse* resp){
        resp->set_status_code(HttpResponse::StatusCode::k200Ok);
        resp->add_header("Content-Type", "text/plain");
        resp->set_body(kBody16K);
    });

    server->AddRoute(HttpRequest::Method::kGet, "/64k", [](const HttpRequest& req, HttpResponse* resp){
        resp->set_status_code(HttpResponse::StatusCode::k200Ok);
        resp->add_header("Content-Type", "text/plain");
        resp->set_body(kBody64K);
    });

    signal_handler.Start(loop.get(), [&server]{
        server->Stop();
    });

    server->Start();

    // 在退出后，排空日志
    Logger::Stop();
    return 0;
}

/*
*   HTTP/1.1 200 OK\r\n			   状态行
*   Content-Encoding: gzip\r\n	   响应头	
*   Content-Type: text/html\r\n
*   Content-Length: 5\r\n
*   \r\n						       空行
*   hello						       响应正文
*
*   status_code_ = 200
*   version_ = HTTP/1.1
*   header_ = {"Content-Encoding" -> "gzip", "Content-Type" -> "text", ...}
*   body_ = "hello"
*/