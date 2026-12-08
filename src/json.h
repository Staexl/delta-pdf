/* Small UTF-16 JSON reader and writer used by the interface bridge. */
#ifndef DD_JSON_H
#define DD_JSON_H
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct JsonValue JsonValue;
struct JsonValue {
    JsonType type;
    double number;          /* JSON_NUMBER, JSON_BOOL (0 or 1) */
    wchar_t *string;        /* JSON_STRING: decoded text. Object members: also carries the key in `key`. */
    wchar_t *key;           /* member name when this value belongs to an object */
    JsonValue *child;       /* first element / member */
    JsonValue *next;        /* next sibling */
    int count;              /* number of children */
};

/* Parses one complete JSON document. Returns NULL on malformed input or allocation failure. */
JsonValue *json_parse(const wchar_t *text);
void json_free(JsonValue *value);

const JsonValue *json_member(const JsonValue *object, const wchar_t *key);
const JsonValue *json_item(const JsonValue *array, int index);
const wchar_t *json_text(const JsonValue *object, const wchar_t *key, const wchar_t *fallback);
double json_number(const JsonValue *object, const wchar_t *key, double fallback);
int json_flag(const JsonValue *object, const wchar_t *key, int fallback);

/* Writer. Commas are inserted automatically. `failed` is set if memory runs out. */
typedef struct {
    wchar_t *data;
    size_t length, capacity;
    int failed;
    int depth;
    unsigned char first[32];
} JsonOut;

void jo_init(JsonOut *out);
void jo_release(JsonOut *out);              /* frees the buffer */
wchar_t *jo_take(JsonOut *out);             /* returns the heap string (caller frees) or NULL when failed */
void jo_begin_object(JsonOut *out);
void jo_end_object(JsonOut *out);
void jo_begin_array(JsonOut *out);
void jo_end_array(JsonOut *out);
void jo_key(JsonOut *out, const wchar_t *key);
void jo_string(JsonOut *out, const wchar_t *text);
void jo_string_utf8(JsonOut *out, const char *text);
void jo_number(JsonOut *out, double value);
void jo_u64(JsonOut *out, uint64_t value);
void jo_int(JsonOut *out, long long value);
void jo_bool(JsonOut *out, int value);
void jo_null(JsonOut *out);
/* key + value shorthands */
void jo_kstring(JsonOut *out, const wchar_t *key, const wchar_t *text);
void jo_kint(JsonOut *out, const wchar_t *key, long long value);
void jo_ku64(JsonOut *out, const wchar_t *key, uint64_t value);
void jo_knumber(JsonOut *out, const wchar_t *key, double value);
void jo_kbool(JsonOut *out, const wchar_t *key, int value);

/* Decodes standard base64 (padding optional, whitespace ignored). Returns a malloc'd buffer or NULL. */
unsigned char *base64_decode(const wchar_t *text, size_t *size);

#endif
