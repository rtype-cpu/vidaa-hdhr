/* Just enough JSON for the relay's answers. A value is read into a tree; anything odd gives NULL. */
#ifndef JSON_H
#define JSON_H
#include <stdlib.h>
#include <string.h>

struct json { char type; char *key, *str; double num; struct json *kid, *next; };   /* type: { [ s n t f 0 */

static void json_free(struct json *j)
{
    while (j) { struct json *n = j->next; json_free(j->kid); free(j->key); free(j->str); free(j); j = n; }
}
static const char *json_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }

static int json_hex(const char *p, unsigned *v)
{
    int i;
    *v = 0;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        *v = *v * 16 + d;
    }
    return 1;
}

static char *json_string(const char **at)
{
    const char *p = *at + 1, *e = p;
    char *out, *o;
    while (*e && *e != '"') { if (*e == '\\' && e[1]) e++; e++; }
    if (*e != '"' || !(out = o = malloc(e - p + 1))) return NULL;
    while (p < e) {
        unsigned c, d;
        if (*p != '\\') { *o++ = *p++; continue; }
        p++;
        switch (*p) {
        case 'n': case 'r': case 't': case 'b': case 'f': *o++ = ' '; p++; break;
        case 'u':
            if (!json_hex(p + 1, &c)) { free(out); return NULL; }
            p += 5;
            if (c >= 0xd800 && c < 0xdc00 && p[0] == '\\' && p[1] == 'u' && json_hex(p + 2, &d) && d >= 0xdc00 && d < 0xe000) {
                c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
                p += 6;
            } else if (c >= 0xd800 && c < 0xe000) c = '?';
            if (!c) c = ' ';
            if (c < 0x80) *o++ = (char)c;
            else if (c < 0x800) { *o++ = (char)(0xc0 | c >> 6); *o++ = (char)(0x80 | (c & 63)); }
            else if (c < 0x10000) { *o++ = (char)(0xe0 | c >> 12); *o++ = (char)(0x80 | (c >> 6 & 63)); *o++ = (char)(0x80 | (c & 63)); }
            else { *o++ = (char)(0xf0 | c >> 18); *o++ = (char)(0x80 | (c >> 12 & 63)); *o++ = (char)(0x80 | (c >> 6 & 63)); *o++ = (char)(0x80 | (c & 63)); }
            break;
        default: *o++ = *p++;
        }
    }
    *o = 0;
    *at = e + 1;
    return out;
}

static struct json *json_value(const char **at, int depth)
{
    struct json *j, **tail;
    const char *p = json_ws(*at);
    char *end;
    if (depth > 20 || !(j = calloc(1, sizeof(*j)))) return NULL;
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        j->type = *p;
        tail = &j->kid;
        p = json_ws(p + 1);
        while (*p != close) {
            char *key = NULL;
            if (close == '}') {
                if (*p != '"' || !(key = json_string(&p))) goto bad;
                p = json_ws(p);
                if (*p != ':') { free(key); goto bad; }
                p++;
            }
            if (!(*tail = json_value(&p, depth + 1))) { free(key); goto bad; }
            (*tail)->key = key;
            tail = &(*tail)->next;
            p = json_ws(p);
            if (*p == ',') { p = json_ws(p + 1); if (*p == close) goto bad; }
            else if (*p != close) goto bad;
        }
        p++;
    } else if (*p == '"') { j->type = 's'; if (!(j->str = json_string(&p))) goto bad; }
    else if (!strncmp(p, "true", 4)) { j->type = 't'; j->num = 1; p += 4; }
    else if (!strncmp(p, "false", 5)) { j->type = 'f'; p += 5; }
    else if (!strncmp(p, "null", 4)) { j->type = '0'; p += 4; }
    else { j->type = 'n'; j->num = strtod(p, &end); if (end == p) goto bad; p = end; }
    *at = p;
    return j;
bad:
    json_free(j);
    return NULL;
}
static struct json *json_read(const char *s) { return s ? json_value(&s, 0) : NULL; }
static struct json *json_get(struct json *j, const char *key)
{
    if (!j || j->type != '{') return NULL;
    for (j = j->kid; j; j = j->next) if (j->key && !strcmp(j->key, key)) return j;
    return NULL;
}
static const char *json_str(struct json *j, const char *key) { j = json_get(j, key); return j && j->type == 's' ? j->str : ""; }
static double json_num(struct json *j, const char *key, double usual) { j = json_get(j, key); return j && (j->type == 'n' || j->type == 't' || j->type == 'f') ? j->num : usual; }
static struct json *json_first(struct json *j) { return j && (j->type == '[' || j->type == '{') ? j->kid : NULL; }
#endif
