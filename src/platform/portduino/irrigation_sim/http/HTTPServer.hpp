#pragma once
// The subset of esp32_https_server that the irrigation endpoints use, fed by the bench instead of a TCP connection.
#include <Arduino.h>
#include <IPAddress.h>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace httpsserver
{
class HTTPRequest;
class HTTPResponse;
typedef void HTTPSCallbackFunction(HTTPRequest *req, HTTPResponse *res);
typedef std::function<void(HTTPRequest *req, HTTPResponse *res, std::function<void()> next)> HTTPSMiddlewareFunction;

struct HTTPHeader {
    std::string _name, _value;
};

class HTTPHeaders
{
  public:
    HTTPHeader *get(const std::string &name)
    {
        for (auto &h : list)
            if (h._name == name)
                return &h;
        return nullptr;
    }
    void set(const std::string &name, const std::string &value)
    {
        if (HTTPHeader *h = get(name))
            h->_value = value;
        else
            list.push_back({name, value});
    }

  private:
    std::vector<HTTPHeader> list;
};

class ResourceParameters
{
  public:
    std::map<std::string, std::string> query;
    bool getQueryParameter(const std::string &name, std::string &value)
    {
        auto it = query.find(name);
        if (it == query.end())
            return false;
        value = it->second;
        return true;
    }
};

class ResourceNode
{
  public:
    ResourceNode(const std::string &path, const std::string &method, const HTTPSCallbackFunction *callback)
        : path(path), method(method), callback(callback)
    {
    }
    const std::string path, method;
    const HTTPSCallbackFunction *callback;
};

class HTTPRequest
{
  public:
    HTTPRequest(void *, HTTPHeaders *headers, ResourceNode *node, std::string method, ResourceParameters *params, std::string url)
        : headers(headers), node(node), method(std::move(method)), params(params), url(std::move(url))
    {
        const HTTPHeader *h = headers->get("Content-Length");
        left = h ? strtoul(h->_value.c_str(), nullptr, 10) : 0;
    }
    void setBody(const uint8_t *data, size_t n)
    {
        body = data;
        bodyLeft = n;
    }
    size_t readBytes(byte *buf, size_t cap)
    {
        size_t n = cap < 512 ? cap : 512; // one TLS/TCP segment at a time, as the library
        if (n > left)
            n = left;
        if (n > bodyLeft)
            n = bodyLeft; // Content-Length larger than what arrives: a client that vanished
        if (n) {
            memcpy(buf, body, n);
            body += n;
            bodyLeft -= n;
            left -= n;
        }
        return n;
    }
    size_t getContentLength() const { return left; }
    std::string getHeader(const std::string &name)
    {
        HTTPHeader *h = headers->get(name);
        return h ? h->_value : "";
    }
    void setHeader(const std::string &name, const std::string &value) { headers->set(name, value); }
    HTTPHeaders *getHTTPHeaders() { return headers; }
    ResourceNode *getResolvedNode() { return node; }
    ResourceParameters *getParams() { return params; }
    std::string getMethod() { return method; }
    std::string getRequestString() { return url; }
    IPAddress getClientIP() { return IPAddress(127, 0, 0, 1); }

  private:
    HTTPHeaders *headers;
    ResourceNode *node;
    std::string method;
    ResourceParameters *params;
    std::string url;
    const uint8_t *body = nullptr;
    size_t left = 0, bodyLeft = 0;
};

class HTTPResponse
{
  public:
    HTTPResponse(char *out, size_t cap) : out(out), cap(cap) {}
    void setStatusCode(uint16_t code) { status = code; }
    void setStatusText(const std::string &) {}
    void setHeader(const std::string &, const std::string &) {}
    bool isHeaderWritten() const { return len != 0; }
    void error() { status = 500; }
    size_t write(const uint8_t *data, size_t n)
    {
        if (len + n > cap)
            return 0;
        memcpy(out + len, data, n);
        len += n;
        return n;
    }
    size_t print(const char *s) { return write(reinterpret_cast<const uint8_t *>(s), strlen(s)); }

    uint16_t status = 200;
    size_t len = 0;

  private:
    char *out;
    size_t cap;
};

class HTTPServer
{
  public:
    void registerNode(ResourceNode *node) { nodes.push_back(node); }
    void addMiddleware(const HTTPSMiddlewareFunction &m) { middleware.push_back(m); }
    void handle(HTTPRequest &req, HTTPResponse &res) { step(0, req, res); }
    ResourceNode *resolve(const std::string &method, const std::string &path)
    {
        for (auto *n : nodes)
            if (n->method == method && n->path == path)
                return n;
        return nullptr;
    }

  private:
    void step(size_t i, HTTPRequest &req, HTTPResponse &res)
    {
        if (i < middleware.size())
            middleware[i](&req, &res, [this, i, &req, &res]() { step(i + 1, req, res); });
        else
            req.getResolvedNode()->callback(&req, &res);
    }
    std::vector<ResourceNode *> nodes;
    std::vector<HTTPSMiddlewareFunction> middleware;
};
} // namespace httpsserver
