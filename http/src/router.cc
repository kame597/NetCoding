#include "router.h"


void Router::AddRoute(HttpRequest::Method method, const std::string &path, Handler handler)
{   
    // 根据传入的（方法 + 路径 -> 可调用对象)的映射关系，插入静态路由表
    RouteKey key{method, path};
    static_routers_[key] = std::move(handler);
}

bool Router::Dispatch(const HttpRequest &req, HttpResponse *resp) const
{
    // 根据req的method和url构造key
    RouteKey key{req.method(), req.url()};
    auto it = static_routers_.find(key);
    if(it == static_routers_.end()) return false;

    // it->second即为对应路由的可调用对象，直接调用
    it->second(req, resp);
    return true;
}

/*
*   自定义哈希
*   根据method和path各获取一个哈希值，结合后返回，用于计算桶号去找键
*/
size_t Router::RouteKeyHash::operator()(const RouteKey &k) const
{
    size_t h1 = std::hash<int>{}(static_cast<int>(k.method));
    size_t h2 = std::hash<std::string>{}(k.path);
    return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));  // 返回size_t值，用于计算桶号去找键
}
