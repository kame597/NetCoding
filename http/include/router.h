#pragma once
#include "common.h"
#include "http_response.h"
#include "http_request.h"
#include <unordered_map>
#include <functional>

class Router{
public:
    DISALLOW_COPY_AND_MOVE(Router);
    // 参数约定：const引用表示输入，指针表示输出且会被修改
    using Handler = std::function<void(const HttpRequest&, HttpResponse*)>;

    // 注册路由，包括请求方法，路径，对应的Handler，填入静态路由表
    void AddRoute(HttpRequest::Method method, const std::string& path, Handler handler);

    // 分派路由，去路由表查询req的方法和路径，如果命中返回true并填写resp，否则返回false
    bool Dispatch(const HttpRequest& req, HttpResponse* resp) const;

    Router() = default;
    ~Router() = default;

private:
    //  RouteKey = method + path
    struct RouteKey{
        HttpRequest::Method method;
        std::string path;
        bool operator==(const RouteKey& rhs)const{
            return method == rhs.method && path == rhs.path;
        }
    };

    // 自定义哈希
    struct RouteKeyHash{
        size_t operator()(const RouteKey& k) const;
    };

    std::unordered_map<RouteKey, Handler, RouteKeyHash> static_routers_;   // 静态路由表，Key是方法 + 路径，Value是对应的可调用对象
};