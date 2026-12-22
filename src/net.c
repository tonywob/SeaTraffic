/*
 * SeaTraffic
 *
 * (c) Tony Wroblewski 2026
 *
 * Fetches a web page, without holding up the sim.
 *
 */

#include "seatraffic.h"

#if IBM
#  include <process.h>
#  include <winhttp.h>
#else
#  include <dlfcn.h>
#  include <pthread.h>
#endif

#define NET_SIZE_MAX (16*1024*1024)	/* Give up on anything larger than this */
#define NET_TIMEOUT 20			/* [s] */

#ifdef _MSC_VER
#  define flag_get(flag) InterlockedCompareExchange(&(flag), 0, 0)
#  define flag_set(flag, value) InterlockedExchange(&(flag), value)
#else
#  define flag_get(flag) __atomic_load_n(&(flag), __ATOMIC_ACQUIRE)
#  define flag_set(flag, value) __atomic_store_n(&(flag), value, __ATOMIC_RELEASE)
#endif

/* Globals. Only the worker thread touches request and response while busy, until it sets finished. */
static struct
{
    char url[512];
    char agent[128];
} request;
static response_t response;
static int busy = 0;
static volatile long cancelled, finished;
#if IBM
static HANDLE thread;
static HINTERNET volatile active;	/* Whoever takes this is responsible for closing it */
static ULONGLONG deadline;
#else
static pthread_t thread;
#endif


/* Add to the response. Returns 0 if we should stop. */
static int receive(const char *data, size_t len)
{
    char *bigger;
    if (flag_get(cancelled) || len > NET_SIZE_MAX - response.len) { return 0; }
#if IBM
    if (GetTickCount64() > deadline) { return 0; }	/* libcurl does this for us */
#endif
    if (!(bigger = realloc(response.text, response.len + len + 1))) { return 0; }
    response.text = bigger;
    memcpy(response.text + response.len, data, len);
    response.len += len;
    response.text[response.len] = '\0';
    return -1;
}


#if IBM

static void closeactive(void)
{
    HINTERNET req = InterlockedExchangePointer((PVOID volatile *) &active, NULL);
    if (req) { WinHttpCloseHandle(req); }	/* Also interrupts anything that's using it */
}


static void fetch(void)
{
    wchar_t host[sizeof(request.url)], path[sizeof(request.url)], agent[sizeof(request.agent)];
    char *slash;
    HINTERNET session = NULL, connection = NULL, req = NULL;
    DWORD status = 0, size, enable;
    SYSTEMTIME date;

    /* Split https://host/path */
    if (strncmp(request.url, "https://", 8) || !(slash = strchr(request.url+8, '/')))
    {
        strcpy(response.error, "Bad URL");
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, slash, -1, path, sizeof(request.url));
    *slash = '\0';
    MultiByteToWideChar(CP_UTF8, 0, request.url+8, -1, host, sizeof(request.url));
    MultiByteToWideChar(CP_UTF8, 0, request.agent, -1, agent, sizeof(request.agent));

    deadline = GetTickCount64() + NET_TIMEOUT*1000;
    if ((session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)) &&
        WinHttpSetTimeouts(session, NET_TIMEOUT*250, NET_TIMEOUT*250, NET_TIMEOUT*250, NET_TIMEOUT*500) &&
        (connection = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0)) &&
        (req = WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)))
    {
        InterlockedExchangePointer((PVOID volatile *) &active, req);
        if (flag_get(cancelled)) { closeactive(); }

        enable = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &enable, sizeof(enable));	/* Not essential */
        enable = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &enable, sizeof(enable));

        size = sizeof(status);
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(req, NULL) &&
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        {
            static char buffer[16384];

            size = sizeof(date);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_DATE | WINHTTP_QUERY_FLAG_SYSTEMTIME, WINHTTP_HEADER_NAME_BY_INDEX, &date, &size, WINHTTP_NO_HEADER_INDEX))
                response.date = utctime(date.wYear, date.wMonth, date.wDay, date.wHour, date.wMinute, date.wSecond);
            size = sizeof(enable);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &enable, &size, WINHTTP_NO_HEADER_INDEX))
                response.retry_after = enable;

            for (;;)
            {
                if (!WinHttpReadData(req, buffer, sizeof(buffer), &size)) { break; }
                if (!size) { response.status = status; break; }		/* Got it all */
                if (!receive(buffer, size)) { break; }
            }
        }
    }
    if (!response.status) { _snprintf(response.error, sizeof(response.error)-1, "Error %lu", GetLastError()); }
    closeactive();
    if (connection) { WinHttpCloseHandle(connection); }
    if (session) { WinHttpCloseHandle(session); }
}

#else

/* Use libcurl, but load it at runtime so that the plugin still works without it. The following are from curl.h, and are
 * part of its stable binary interface. */
typedef void CURL;
#define CURL_GLOBAL_DEFAULT 3
#define CURLINFO_RESPONSE_CODE 0x200002
#define CURL_ERROR_SIZE 256
#define CURLOPT_WRITEDATA 10001
#define CURLOPT_URL 10002
#define CURLOPT_ERRORBUFFER 10010
#define CURLOPT_USERAGENT 10018
#define CURLOPT_HEADERDATA 10029
#define CURLOPT_ACCEPT_ENCODING 10102
#define CURLOPT_WRITEFUNCTION 20011
#define CURLOPT_HEADERFUNCTION 20079
#define CURLOPT_XFERINFOFUNCTION 20219
#define CURLOPT_TIMEOUT 13
#define CURLOPT_NOPROGRESS 43
#define CURLOPT_CONNECTTIMEOUT 78
#define CURLOPT_NOSIGNAL 99
#define CURLOPT_PROTOCOLS 181
#define CURLOPT_QUICK_EXIT 322
#define CURLPROTO_HTTPS 2

static struct
{
    void *lib;
    int (*global_init)(long flags);
    CURL *(*easy_init)(void);
    int (*easy_setopt)(CURL *curl, int option, ...);
    int (*easy_perform)(CURL *curl);
    int (*easy_getinfo)(CURL *curl, int info, ...);
    void (*easy_cleanup)(CURL *curl);
    const char *(*easy_strerror)(int code);
    time_t (*getdate)(const char *date, const time_t *unused);
} curl;


static size_t curl_body(char *data, size_t size, size_t n, void *unused)
{
    return receive(data, size*n) ? size*n : 0;
}


static size_t curl_header(char *data, size_t size, size_t n, void *unused)
{
    char buffer[64];
    size_t len = size*n < sizeof(buffer) ? size*n : sizeof(buffer)-1;

    memcpy(buffer, data, len);
    buffer[len] = '\0';
    if (!strncasecmp(buffer, "date:", 5))
    {
        time_t date = curl.getdate(buffer+5, NULL);
        if (date > 0) { response.date = (double) date; }
    }
    else if (!strncasecmp(buffer, "retry-after:", 12))
    {
        response.retry_after = atoi(buffer+12);
    }
    return size*n;
}


static int curl_progress(void *unused, long long dltotal, long long dlnow, long long ultotal, long long ulnow)
{
    return flag_get(cancelled) ? 1 : 0;
}


static void fetch(void)
{
    char error[CURL_ERROR_SIZE] = "";
    CURL *handle = curl.easy_init();
    int code;

    if (!handle)
    {
        strcpy(response.error, "Can't initialise curl");
        return;
    }
    curl.easy_setopt(handle, CURLOPT_URL, request.url);
    curl.easy_setopt(handle, CURLOPT_USERAGENT, request.agent);
    curl.easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");	/* Whatever compression it supports */
    curl.easy_setopt(handle, CURLOPT_PROTOCOLS, (long) CURLPROTO_HTTPS);
    curl.easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl.easy_setopt(handle, CURLOPT_QUICK_EXIT, 1L);		/* Don't wait for DNS if cancelled. libcurl 7.87+ */
    curl.easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, (long) NET_TIMEOUT/2);
    curl.easy_setopt(handle, CURLOPT_TIMEOUT, (long) NET_TIMEOUT);
    curl.easy_setopt(handle, CURLOPT_ERRORBUFFER, error);
    curl.easy_setopt(handle, CURLOPT_WRITEFUNCTION, curl_body);
    curl.easy_setopt(handle, CURLOPT_HEADERFUNCTION, curl_header);
    curl.easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, curl_progress);
    curl.easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    code = curl.easy_perform(handle);
    if (!code)
    {
        long status = 0;
        curl.easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
        response.status = (int) status;
    }
    else
    {
        snprintf(response.error, sizeof(response.error), "%s", *error ? error : curl.easy_strerror(code));
    }
    curl.easy_cleanup(handle);
}

#endif


/* Worker thread */
#if IBM
static unsigned __stdcall worker(void *unused)
#else
static void *worker(void *unused)
#endif
{
    fetch();
    flag_set(finished, 1);
    return 0;
}


/* One-time initialisation. Returns 0 if we can't fetch pages on this system. */
int net_init(void)
{
#if !IBM
    static const char *names[] =
    {
#if APL
        "/usr/lib/libcurl.4.dylib",
#else
        "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so",
#endif
    };
    int i;

    if (curl.lib) { return -1; }
    for (i=0; i<(int) (sizeof(names)/sizeof(names[0])) && !curl.lib; i++)
        curl.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!curl.lib) { return 0; }
    *(void **) &curl.global_init   = dlsym(curl.lib, "curl_global_init");
    *(void **) &curl.easy_init     = dlsym(curl.lib, "curl_easy_init");
    *(void **) &curl.easy_setopt   = dlsym(curl.lib, "curl_easy_setopt");
    *(void **) &curl.easy_perform  = dlsym(curl.lib, "curl_easy_perform");
    *(void **) &curl.easy_getinfo  = dlsym(curl.lib, "curl_easy_getinfo");
    *(void **) &curl.easy_cleanup  = dlsym(curl.lib, "curl_easy_cleanup");
    *(void **) &curl.easy_strerror = dlsym(curl.lib, "curl_easy_strerror");
    *(void **) &curl.getdate       = dlsym(curl.lib, "curl_getdate");
    if (!curl.global_init || !curl.easy_init || !curl.easy_setopt || !curl.easy_perform || !curl.easy_getinfo ||
        !curl.easy_cleanup || !curl.easy_strerror || !curl.getdate || curl.global_init(CURL_GLOBAL_DEFAULT))
    {
        dlclose(curl.lib);
        curl.lib = NULL;
        return 0;
    }
#endif
    return -1;
}


/* Start fetching a page in the background. Returns 0 on failure, including if we're already fetching one. */
int net_start(const char *url, const char *agent)
{
    if (busy) { return 0; }
    snprintf(request.url, sizeof(request.url), "%s", url);
    snprintf(request.agent, sizeof(request.agent), "%s", agent);
    memset(&response, 0, sizeof(response));
    flag_set(cancelled, 0);
    flag_set(finished, 0);
#if IBM
    busy = (thread = (HANDLE) _beginthreadex(NULL, 0, worker, NULL, 0, NULL)) != 0;
#else
    busy = !pthread_create(&thread, NULL, worker, NULL);
#endif
    return busy;
}


static void join(void)
{
#if IBM
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
    busy = 0;
}


/* Returns the response if we've got one, or NULL if we're still waiting. Caller must free response->text. */
response_t *net_finish(void)
{
    if (!busy || !flag_get(finished)) { return NULL; }
    join();
    if (flag_get(cancelled))
    {
        free(response.text);
        response.text = NULL;
        return NULL;
    }
    return &response;
}


/* We're no longer interested in any fetch that's in progress. Doesn't wait for it to stop. */
void net_abandon(void)
{
    if (busy)
    {
        flag_set(cancelled, 1);
#if IBM
        closeactive();
#endif
    }
}


/* Stop any fetch that's in progress, and wait until it has. Must be called before our code is unloaded. */
void net_cancel(void)
{
    if (busy)
    {
        net_abandon();
        join();
        free(response.text);
        response.text = NULL;
    }
}
