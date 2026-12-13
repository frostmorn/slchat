#include "proto/http.h"

#include "config.h"

#include <stdio.h>

static size_t write_cb(char* p, size_t sz, size_t n, void* ud)
{
    std::string* s = (std::string*)ud;
    s->append(p, sz * n);
    return sz * n;
}

/* the settings every request here shares; the caller keeps `body`, `hdrs` and `resp` alive */
static CURL* http_prepare(const std::string& url, const std::string* post_body, curl_slist* hdrs,
                          std::string* resp, long timeout_s)
{
    CURL* e = curl_easy_init();
    if (!e) return NULL;
    curl_easy_setopt(e, CURLOPT_URL, url.c_str());
    if (post_body) {
        curl_easy_setopt(e, CURLOPT_POST, 1L);
        curl_easy_setopt(e, CURLOPT_POSTFIELDS, post_body->c_str());
        curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE, (long)post_body->size());
    } else {
        curl_easy_setopt(e, CURLOPT_HTTPGET, 1L);
    }
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, resp);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, CHANNEL_NAME "/" CLIENT_VERSION);
    return e;
}

bool http_init(Http* h, void* ctx, bool verbose)
{
    h->multi = curl_multi_init();
    h->verbose = verbose;
    h->ctx = ctx;
    return h->multi != NULL;
}

void http_close(Http* h)
{
    if (h->multi) curl_multi_cleanup(h->multi);
    h->multi = NULL;
}

void http_cancel(Http* h, HttpReq* r)
{
    if (!r->active) return;
    curl_multi_remove_handle(h->multi, r->easy);
    curl_easy_cleanup(r->easy);
    if (r->hdrs) curl_slist_free_all(r->hdrs);
    r->easy = NULL; r->hdrs = NULL; r->active = false;
}

void http_start(Http* h, HttpReq* r, const char* name, HttpDone done, const std::string& url,
                const std::string& body, long timeout_s, bool is_get)
{
    http_cancel(h, r);
    r->body = body;
    r->resp.clear();
    r->name = name;
    r->done = done;
    r->hdrs = curl_slist_append(NULL, "Accept: application/llsd+xml");
    if (!is_get) r->hdrs = curl_slist_append(r->hdrs, "Content-Type: application/llsd+xml");
    r->easy = http_prepare(url, is_get ? NULL : &r->body, r->hdrs, &r->resp, timeout_s);
    if (!r->easy) { curl_slist_free_all(r->hdrs); r->hdrs = NULL; return; }
    if (h->verbose) {
        printf("[v] HTTP OUT [kind %s] %s URL: %s\nBODY:\n%s\n", name, is_get ? "GET" : "POST", url.c_str(), body.c_str());
        fflush(stdout);
    }
    curl_easy_setopt(r->easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(r->easy, CURLOPT_PRIVATE, r);
    curl_multi_add_handle(h->multi, r->easy);
    r->active = true;
}

void http_pump(Http* h)
{
    if (!h->multi) return;
    int running = 0;
    curl_multi_perform(h->multi, &running);
    int left = 0;
    CURLMsg* m;
    while ((m = curl_multi_info_read(h->multi, &left)) != NULL) {
        if (m->msg != CURLMSG_DONE) continue;
        CURL* easy = m->easy_handle;
        HttpReq* r = NULL;
        curl_easy_getinfo(easy, CURLINFO_PRIVATE, &r);
        if (!r || !r->active || r->easy != easy) continue;   /* cancelled meanwhile */

        HttpResult res;
        res.req = r;
        res.rc = m->data.result;
        res.status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &res.status);
        res.body.swap(r->resp);
        if (h->verbose) {
            printf("[v] HTTP IN [kind %s] status: %ld (curl: %d) len: %zu\nRESP:\n%s\n",
                   r->name, res.status, (int)res.rc, res.body.size(), res.body.c_str());
            fflush(stdout);
        }
        HttpDone done = r->done;
        http_cancel(h, r);                              /* removes + frees the handle */
        if (done) done(h->ctx, res);
    }
}

CURLcode http_post_sync(const std::string& url, const std::string& body, const char* content_type,
                        long timeout_s, long* status, std::string* resp)
{
    std::string ct = std::string("Content-Type: ") + content_type;
    curl_slist* hdrs = curl_slist_append(NULL, ct.c_str());
    CURL* e = http_prepare(url, &body, hdrs, resp, timeout_s);
    if (!e) { curl_slist_free_all(hdrs); *status = 0; return CURLE_FAILED_INIT; }
    CURLcode rc = curl_easy_perform(e);
    *status = 0;
    curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, status);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(e);
    return rc;
}
