/*
 * myscreen.h - MyScreen API client for C, single header, Windows only (WinHTTP).
 *
 * In exactly one .c file:
 *     #define MYSCREEN_IMPLEMENTATION
 *     #include "myscreen.h"
 * and link winhttp.lib (MSVC: automatic via #pragma; MinGW/clang: -lwinhttp).
 *
 *     myscreen_client ms;
 *     if (myscreen_init(&ms, NULL) == MYSCREEN_OK) {          // NULL reads %APPDATA%\MyScreen\api-token
 *         myscreen_stream_start_desktop(&ms, GetCurrentProcessId());
 *         myscreen_wait_for_stream(&ms, 45000);
 *         myscreen_notify(&ms, "Level 3", "Boss ahead", 4);
 *         myscreen_stream_stop(&ms);
 *         myscreen_close(&ms);
 *     }
 *
 * Every call blocks (stream start can take several seconds), so call them from a worker thread,
 * never the render loop. Each returns MYSCREEN_OK, a negative MYSCREEN_E_* transport error, or
 * the HTTP status (> 0) when the API refused. The response body is kept in ms.response.
 */
#ifndef MYSCREEN_H
#define MYSCREEN_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MYSCREEN_OK           0
#define MYSCREEN_E_TOKEN     -1  /* api-token file missing or unreadable */
#define MYSCREEN_E_CONNECT   -2  /* MyScreen isn't running, or the port is wrong */
#define MYSCREEN_E_REQUEST   -3  /* sending or receiving failed */
#define MYSCREEN_E_ARGUMENT  -4  /* a value was too long or missing */

#define MYSCREEN_RESPONSE_SIZE 8192

typedef struct myscreen_client {
    void *session;                       /* HINTERNET */
    void *connection;                    /* HINTERNET */
    char token[128];
    unsigned short port;                 /* "Port" in %APPDATA%\MyScreen\api.json, else 47800 */
    unsigned long timeout_ms;            /* default 60000 */
    int status;                          /* last HTTP status */
    char response[MYSCREEN_RESPONSE_SIZE]; /* last response body, NUL-terminated, may be cut */
} myscreen_client;

int  myscreen_init(myscreen_client *c, const char *token /* NULL reads the token file */);
void myscreen_close(myscreen_client *c);

int myscreen_health(myscreen_client *c);
int myscreen_status(myscreen_client *c);                       /* JSON in c->response */
int myscreen_stream_active(myscreen_client *c, int *active);   /* *active = 1 when the SHIELD is connected */
int myscreen_wait_for_stream(myscreen_client *c, unsigned long timeout_ms);
int myscreen_stream_start_desktop(myscreen_client *c, unsigned long focus_pid /* 0 for none */);
int myscreen_stream_start_game(myscreen_client *c, const char *game);
int myscreen_stream_stop(myscreen_client *c);
int myscreen_notify(myscreen_client *c, const char *title, const char *text, int seconds);
int myscreen_apply_profile(myscreen_client *c, const char *profile_id);
int myscreen_screen_blank(myscreen_client *c, int seconds /* 0 for one hour */);
int myscreen_screen_unblank(myscreen_client *c);

#ifdef __cplusplus
}
#endif

#endif /* MYSCREEN_H */

#ifdef MYSCREEN_IMPLEMENTATION

#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#endif

static int myscreen__read_token(char *out, size_t size)
{
    char appdata[MAX_PATH];
    char path[MAX_PATH + 32];
    DWORD n = GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return MYSCREEN_E_TOKEN;
    snprintf(path, sizeof path, "%s\\MyScreen\\api-token", appdata);

    FILE *f = fopen(path, "rb");
    if (!f) return MYSCREEN_E_TOKEN;
    size_t len = fread(out, 1, size - 1, f);
    fclose(f);
    out[len] = '\0';
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' || out[len - 1] == ' ')) out[--len] = '\0';
    return len >= 32 ? MYSCREEN_OK : MYSCREEN_E_TOKEN;
}

/* The port the tray app listens on: "Port" in %APPDATA%\MyScreen\api.json, else 47800. */
static unsigned short myscreen__read_port(void)
{
    char appdata[MAX_PATH];
    char path[MAX_PATH + 32];
    char buf[4096];
    DWORD n = GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return 47800;
    snprintf(path, sizeof path, "%s\\MyScreen\\api.json", appdata);

    FILE *f = fopen(path, "rb");
    if (!f) return 47800;
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = '\0';
    const char *p = strstr(buf, "\"Port\"");
    if (!p) return 47800;
    p += 6;
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n') p++;
    long port = strtol(p, NULL, 10);
    return port > 0 && port < 65536 ? (unsigned short)port : 47800;
}

int myscreen_init(myscreen_client *c, const char *token)
{
    memset(c, 0, sizeof *c);
    c->port = myscreen__read_port();
    c->timeout_ms = 60000;

    if (token) {
        size_t len = strlen(token);
        if (len >= sizeof c->token) return MYSCREEN_E_ARGUMENT;
        memcpy(c->token, token, len + 1);
    } else {
        int r = myscreen__read_token(c->token, sizeof c->token);
        if (r != MYSCREEN_OK) return r;
    }

    c->session = WinHttpOpen(L"myscreen-c/1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!c->session) return MYSCREEN_E_CONNECT;
    WinHttpSetTimeouts(c->session, 5000, 5000, (int)c->timeout_ms, (int)c->timeout_ms);
    c->connection = WinHttpConnect(c->session, L"127.0.0.1", c->port, 0);
    if (!c->connection) {
        WinHttpCloseHandle(c->session);
        c->session = NULL;
        return MYSCREEN_E_CONNECT;
    }
    return MYSCREEN_OK;
}

void myscreen_close(myscreen_client *c)
{
    if (c->connection) WinHttpCloseHandle(c->connection);
    if (c->session) WinHttpCloseHandle(c->session);
    c->connection = c->session = NULL;
}

/* Appends s to out as a JSON string literal, quotes included. */
static int myscreen__json_string(char *out, size_t size, size_t *pos, const char *s)
{
    #define MYSCREEN__PUT(ch) do { if (*pos + 1 >= size) return MYSCREEN_E_ARGUMENT; out[(*pos)++] = (ch); } while (0)
    MYSCREEN__PUT('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') { MYSCREEN__PUT('\\'); MYSCREEN__PUT((char)*p); }
        else if (*p == '\n') { MYSCREEN__PUT('\\'); MYSCREEN__PUT('n'); }
        else if (*p == '\r') { MYSCREEN__PUT('\\'); MYSCREEN__PUT('r'); }
        else if (*p == '\t') { MYSCREEN__PUT('\\'); MYSCREEN__PUT('t'); }
        else if (*p < 0x20) {
            if (*pos + 7 >= size) return MYSCREEN_E_ARGUMENT;
            *pos += (size_t)snprintf(out + *pos, size - *pos, "\\u%04x", *p);
        }
        else MYSCREEN__PUT((char)*p);  /* UTF-8 bytes pass through unchanged */
    }
    MYSCREEN__PUT('"');
    out[*pos] = '\0';
    return MYSCREEN_OK;
    #undef MYSCREEN__PUT
}

static int myscreen__request(myscreen_client *c, const wchar_t *method, const char *path, const char *body)
{
    wchar_t wpath[512];
    wchar_t headers[256];
    c->status = 0;
    c->response[0] = '\0';
    if (!c->connection) return MYSCREEN_E_CONNECT;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 512) == 0) return MYSCREEN_E_ARGUMENT;

    HINTERNET req = WinHttpOpenRequest(c->connection, method, wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!req) return MYSCREEN_E_REQUEST;

    swprintf(headers, 256, L"Authorization: Bearer %hs\r\nContent-Type: application/json\r\n", c->token);
    DWORD body_len = body ? (DWORD)strlen(body) : 0;
    int result = MYSCREEN_E_REQUEST;

    if (!WinHttpSendRequest(req, headers, (DWORD)-1L, (LPVOID)body, body_len, body_len, 0)
        || !WinHttpReceiveResponse(req, NULL)) {
        DWORD err = GetLastError();
        result = (err == ERROR_WINHTTP_CANNOT_CONNECT || err == ERROR_WINHTTP_CONNECTION_ERROR) ? MYSCREEN_E_CONNECT : MYSCREEN_E_REQUEST;
        goto done;
    }

    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    c->status = (int)status;

    size_t total = 0;
    for (;;) {
        DWORD available = 0, read = 0;
        if (!WinHttpQueryDataAvailable(req, &available) || available == 0) break;
        char chunk[1024];
        if (available > sizeof chunk) available = sizeof chunk;
        if (!WinHttpReadData(req, chunk, available, &read) || read == 0) break;
        size_t room = MYSCREEN_RESPONSE_SIZE - 1 - total;
        size_t keep = read < room ? read : room;
        memcpy(c->response + total, chunk, keep);
        total += keep;
    }
    c->response[total] = '\0';
    result = (status >= 200 && status < 300) ? MYSCREEN_OK : (int)status;

done:
    WinHttpCloseHandle(req);
    return result;
}

int myscreen_health(myscreen_client *c) { return myscreen__request(c, L"GET", "/api/v1/health", NULL); }
int myscreen_status(myscreen_client *c) { return myscreen__request(c, L"GET", "/api/v1/status", NULL); }
int myscreen_stream_stop(myscreen_client *c) { return myscreen__request(c, L"POST", "/api/v1/stream/stop", "{}"); }

int myscreen_screen_unblank(myscreen_client *c) { return myscreen__request(c, L"POST", "/api/v1/screen/unblank", "{}"); }

int myscreen_screen_blank(myscreen_client *c, int seconds)
{
    char body[32];
    if (seconds > 0) snprintf(body, sizeof body, "{\"seconds\":%d}", seconds);
    else snprintf(body, sizeof body, "{}");
    return myscreen__request(c, L"POST", "/api/v1/screen/blank", body);
}

int myscreen_stream_active(myscreen_client *c, int *active)
{
    int r = myscreen_status(c);
    *active = (r == MYSCREEN_OK && strstr(c->response, "\"streamActive\":true") != NULL);
    return r;
}

int myscreen_wait_for_stream(myscreen_client *c, unsigned long timeout_ms)
{
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    int active = 0;
    while (GetTickCount64() < deadline) {
        int r = myscreen_stream_active(c, &active);
        if (r != MYSCREEN_OK) return r;
        if (active) return MYSCREEN_OK;
        Sleep(1500);
    }
    return 408; /* timed out, as an HTTP-style status */
}

int myscreen_stream_start_desktop(myscreen_client *c, unsigned long focus_pid)
{
    char body[96];
    if (focus_pid) snprintf(body, sizeof body, "{\"mode\":\"desktop\",\"focusPid\":%lu}", focus_pid);
    else snprintf(body, sizeof body, "{\"mode\":\"desktop\"}");
    return myscreen__request(c, L"POST", "/api/v1/stream/start", body);
}

int myscreen_stream_start_game(myscreen_client *c, const char *game)
{
    char body[512];
    size_t pos = 0;
    if (!game) return MYSCREEN_E_ARGUMENT;
    pos += (size_t)snprintf(body, sizeof body, "{\"mode\":\"game\",\"game\":");
    if (myscreen__json_string(body, sizeof body - 1, &pos, game) != MYSCREEN_OK) return MYSCREEN_E_ARGUMENT;
    body[pos++] = '}';
    body[pos] = '\0';
    return myscreen__request(c, L"POST", "/api/v1/stream/start", body);
}

int myscreen_notify(myscreen_client *c, const char *title, const char *text, int seconds)
{
    char body[4096];
    size_t pos = 0;
    pos += (size_t)snprintf(body, sizeof body, "{\"seconds\":%d", seconds > 0 ? seconds : 5);
    if (title) {
        pos += (size_t)snprintf(body + pos, sizeof body - pos, ",\"title\":");
        if (myscreen__json_string(body, sizeof body - 2, &pos, title) != MYSCREEN_OK) return MYSCREEN_E_ARGUMENT;
    }
    if (text) {
        pos += (size_t)snprintf(body + pos, sizeof body - pos, ",\"text\":");
        if (myscreen__json_string(body, sizeof body - 2, &pos, text) != MYSCREEN_OK) return MYSCREEN_E_ARGUMENT;
    }
    body[pos++] = '}';
    body[pos] = '\0';
    return myscreen__request(c, L"POST", "/api/v1/notify", body);
}

int myscreen_apply_profile(myscreen_client *c, const char *profile_id)
{
    char path[256];
    for (const char *p = profile_id; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_')) return MYSCREEN_E_ARGUMENT;
    }
    if (snprintf(path, sizeof path, "/api/v1/profiles/%s/apply", profile_id) >= (int)sizeof path) return MYSCREEN_E_ARGUMENT;
    return myscreen__request(c, L"POST", path, "{}");
}

#endif /* MYSCREEN_IMPLEMENTATION */
