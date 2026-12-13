/* http.h - asynchronous HTTP requests on one curl_multi, and one blocking POST for the login.
 *
 * A request is a HttpReq owned by the caller; when it completes, its `done` callback runs
 * (from http_pump) with the result.  The request is already released then, so the callback may
 * start the same HttpReq again.  This layer knows nothing about what the requests are for. */
#pragma once

#include <curl/curl.h>
#include <string>

struct Http {
    CURLM* multi;
    bool   verbose;                    /* log every request and reply */
    void*  ctx;                        /* handed to every callback */
};

struct HttpReq;

struct HttpResult {
    const HttpReq* req;                /* which request this answers (already released) */
    CURLcode    rc;                    /* the transport's verdict: CURLE_OK, a timeout, ... */
    long        status;                /* HTTP status as curl saw it (0 if nothing arrived) */
    std::string body;
    long ok_status() const { return rc == CURLE_OK ? status : 0; }   /* 0 unless the transfer succeeded */
};

typedef void (*HttpDone)(void* ctx, const HttpResult& res);

struct HttpReq {
    CURL*        easy;
    curl_slist*  hdrs;
    std::string  body;                 /* POST body: must outlive the transfer */
    std::string  resp;
    const char*  name;                 /* for the verbose log */
    HttpDone     done;
    bool         active;
};

bool http_init(Http* h, void* ctx, bool verbose);
void http_close(Http* h);

void http_start(Http* h, HttpReq* r, const char* name, HttpDone done, const std::string& url,
                const std::string& body, long timeout_s, bool is_get = false);
void http_cancel(Http* h, HttpReq* r);            /* no-op when not active */
void http_pump(Http* h);                          /* run transfers, call `done` for those that finished */

/* A blocking POST.  Returns curl's result; *status gets the HTTP status and *resp the reply. */
CURLcode http_post_sync(const std::string& url, const std::string& body, const char* content_type,
                        long timeout_s, long* status, std::string* resp);

/* Adapters, so a handler can keep a natural signature:
 *    void on_x(Client* cl, long status, const std::string& body)   -> http_status_cb<Client, on_x>
 *    void on_y(Client* cl, CURLcode rc, long status, const std::string& body) -> http_full_cb<Client, on_y>
 * "status" is 0 unless the transfer itself succeeded. */
template <class C, void (*H)(C*, long, const std::string&)>
void http_status_cb(void* ctx, const HttpResult& r) { H((C*)ctx, r.ok_status(), r.body); }

template <class C, void (*H)(C*, CURLcode, long, const std::string&)>
void http_full_cb(void* ctx, const HttpResult& r) { H((C*)ctx, r.rc, r.status, r.body); }
