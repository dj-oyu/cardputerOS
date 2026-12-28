/* apps/settings/infer_cfg.c: the file of the inference server and the addresses people type. */
#include "infer_cfg.h"
#include <stdio.h>
#include <string.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); bad++; } } while (0)

static void url(const char *typed, int api, const char *want)
{
    char out[200] = "";
    const int rc = infer_url(typed, api, out, sizeof(out));
    if (want ? rc || strcmp(out, want) : !rc) { printf("%s -> %d %s\n", typed, rc, out); bad++; }
}

int main(void)
{
    infer_cfg_t c, d;
    char text[2048];
    url("192.168.0.10:8080", INFER_CHAT, "http://192.168.0.10:8080/v1/chat/completions");
    url(" 192.168.0.10:8080/ ", INFER_RESPONSES, "http://192.168.0.10:8080/v1/responses");
    url("pc.local", INFER_CHAT, "http://pc.local/v1/chat/completions");
    url("pc", INFER_CHAT, "http://pc/v1/chat/completions");
    url("example.org", INFER_CHAT, "https://example.org/v1/chat/completions");
    url("example.org/api/v1", INFER_CHAT, "https://example.org/api/v1/chat/completions");
    url("api.openai.com", INFER_CHAT, "https://api.openai.com/v1/responses");
    url("https://api.openai.com/v1/chat/completions", INFER_RESPONSES, "https://api.openai.com/v1/chat/completions");
    url("http://example.org/v1/responses", INFER_CHAT, "http://example.org/v1/responses");
    url("https://api.anthropic.com", INFER_CHAT, "https://api.anthropic.com/v1/messages");
    url("generativelanguage.googleapis.com", INFER_CHAT, "https://generativelanguage.googleapis.com/v1beta/interactions");
    url("openrouter.ai", INFER_RESPONSES, "https://openrouter.ai/api/v1/chat/completions");
    url("openrouter.ai/api/v1/messages", INFER_CHAT, "https://openrouter.ai/api/v1/messages");
    url("api.openai.com.example.org", INFER_CHAT, "https://api.openai.com.example.org/v1/chat/completions");
    url("h:1/x", INFER_MESSAGES, "http://h:1/x/messages");
    static const char *const wrong[] = { "", "   ", "ftp://a", "a b", "http://", "a:", "a:0", "a:99999", "a:12x", "u@h", "a?b", "a/#", "日本", "a\"b", "http://http://a" };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(wrong); i++) url(wrong[i], INFER_CHAT, NULL);
    memset(text, 'a', 300);
    text[300] = 0;
    url(text, INFER_CHAT, NULL);
    text[190] = 0;
    url(text, INFER_CHAT, NULL);

    CHECK(!infer_parse("{ \"name\":\"家\",\"stateless\":true,\"url\" : \"https:\\/\\/a\\u002fb\", \"n\":[1,{\"x\":\"]}\"}],\"model\":\"\\u3042\\\"\",\"key\":\"k\\\\\","
                       "\"images\":true,\"privateTest\":false,\"effort\":\"low\",\"t\":-1.5e3 }\n", &c));
    CHECK(!strcmp(c.name, "家") && c.stateless && !strcmp(c.url, "https://a/b") && !strcmp(c.model, "あ\"") && !strcmp(c.key, "k\\") && c.images && !c.plain && !strcmp(c.effort, "low"));
    CHECK(!strcmp(c.other, ",\"n\":[1,{\"x\":\"]}\"}],\"t\":-1.5e3"));
    CHECK(!infer_format(&c, text, sizeof(text)) && !infer_parse(text, &d) && !memcmp(&c, &d, sizeof(c)));
    CHECK(infer_format(&c, text, 40));
    CHECK(!infer_parse("{}", &c) && !c.url[0]);
    static const char *const broken[] = { "", "[]", "{", "{\"a\"}", "{\"a\":}", "{\"a\":1", "{\"a\":1,}", "{\"a\":1}x", "{\"url\":5}", "{\"url\":\"a",
                                          "{\"url\":\"\\x\"}", "{\"url\":\"\\u00\"}", "{\"a\":[1}", "{\"a\":[1", "{\"key\":\"a\nb\"}" };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(broken); i++) if (!infer_parse(broken[i], &c)) { printf("accepted %s\n", broken[i]); bad++; }
    memset(text, 'a', sizeof(text));
    memcpy(text, "{\"key\":\"", 8);
    strcpy(text + 300, "\"}");
    CHECK(infer_parse(text, &c));

    CHECK(!infer_url("h:1", INFER_CHAT, c.url, sizeof(c.url)));
    infer_set_api(&c, INFER_RESPONSES);
    CHECK(!strcmp(c.url, "http://h:1/v1/responses") && infer_api(c.url) == INFER_RESPONSES && infer_is_http(c.url));
    infer_set_api(&c, INFER_RESPONSES);
    infer_set_api(&c, INFER_CHAT);
    CHECK(!strcmp(c.url, "http://h:1/v1/chat/completions"));
    CHECK(infer_same_server(c.url, "http://h:1/x") && !infer_same_server(c.url, "http://h:12/v1") && !infer_same_server(c.url, "https://h:1/v1") && !infer_same_server(c.url, ""));
    infer_host(c.url, text, sizeof(text));
    CHECK(!strcmp(text, "h:1"));
    CHECK(infer_service("https://openrouter.ai/api/v1/messages") == &infer_services[3] && !infer_service(c.url));
    static const char *const ids[][2] = { { "Google Gemini", "google-gemini" }, { "192.168.0.10:8080", "192-168-0-10-8080" }, { "家", "server" }, { "--a..B!", "a-b" } };
    for (size_t i = 0; i < CZ_ARRAY_SIZE(ids); i++) {
        infer_id(ids[i][0], text, 40);
        if (strcmp(text, ids[i][1])) { printf("id %s -> %s\n", ids[i][0], text); bad++; }
    }
    infer_id("abcdef", text, 4);
    CHECK(!strcmp(text, "abc"));
    CHECK(infer_id_ok("a.b_c-1") && !infer_id_ok("") && !infer_id_ok("../a") && !infer_id_ok(".a") && !infer_id_ok("a/b"));
    CHECK(!infer_parse("{\"server\":\"openai\"}", &c) && !strcmp(c.server, "openai"));
    CHECK(!infer_format(&c, text, sizeof(text)) && !strcmp(text, "{\"server\":\"openai\"}\n"));
    printf("inference settings: %d failures\n", bad);
    return bad != 0;
}
