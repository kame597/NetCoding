#pragma once
#include <string>
#include <memory>
#include "http_request.h"
#include "common.h"
#include "buffer.h"


class HttpContext{
public:
    DISALLOW_COPY_AND_MOVE(HttpContext);
    enum class HttpRequestParseState{   //HTTP请求解析状态
        kExpectRequestLine,     //请求行    
        kExpectHeaderLine,  //首部行
        kExpectBody,    //请求实体
        kGotAll     //收集完毕
    };

    // 解析的最终结果
    enum class ParseResult{
        kNeedMore,
        kGotAll,
        kError
    };

    //表示单步解析步骤的结果状态
    enum class ParseState{
        kNeedMore,  //数据不完整，等待更多数据
        kOk,        //本步完成
        kError      //报文非法
    };

    static constexpr size_t kDefaultMaxBodySize = 8 * 1024 * 1024;  // 限定默认body的最大上限为8MB，可通过构造函数或接口函数更改

    explicit HttpContext(size_t max_body_size = kDefaultMaxBodySize);
    ~HttpContext();
    ParseResult ParseRequest(Buffer* buf);   //解析请求

    bool GotAll() const {return state_ == HttpRequestParseState::kGotAll;}
    void Reset();
    const HttpRequest& request() const {return request_;}
    void set_max_body_size(size_t size){max_body_size_ = size;}

private:
    ParseState ParseRequestLine(Buffer*);    //解析请求行
    ParseState ParseHeaders(Buffer*);        //解析首部行
    ParseState ParseBody(Buffer*);           //解析信息主体
    bool ParseUrl(const std::string&);    //解析Url
    HttpRequest request_;
    HttpRequestParseState state_;
    size_t max_body_size_;
};


