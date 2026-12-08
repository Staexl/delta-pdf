#include "json.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- reader */

#define JSON_MAX_DEPTH 48

typedef struct {
    const wchar_t *cursor;
    int failed;
} Reader;

static void skip_space(Reader *reader) {
    while (*reader->cursor == L' ' || *reader->cursor == L'\t' || *reader->cursor == L'\r' || *reader->cursor == L'\n') {
        ++reader->cursor;
    }
}

static int hex_digit(wchar_t character) {
    if (character >= L'0' && character <= L'9') return character - L'0';
    if (character >= L'a' && character <= L'f') return character - L'a' + 10;
    if (character >= L'A' && character <= L'F') return character - L'A' + 10;
    return -1;
}

/* Reads a quoted string starting at the opening quote. Returns a heap copy with escapes decoded. */
static wchar_t *read_string(Reader *reader) {
    if (*reader->cursor != L'"') { reader->failed = 1; return NULL; }
    const wchar_t *start = ++reader->cursor;
    size_t length = 0;
    for (const wchar_t *scan = start; *scan != L'"'; ++scan) {
        if (!*scan) { reader->failed = 1; return NULL; }
        if (*scan == L'\\') {
            if (!scan[1]) { reader->failed = 1; return NULL; }
            ++scan;
        }
        ++length;
    }
    wchar_t *text = malloc((length + 1) * sizeof(wchar_t));
    if (!text) { reader->failed = 1; return NULL; }
    size_t used = 0;
    while (*reader->cursor != L'"') {
        wchar_t character = *reader->cursor++;
        if (character != L'\\') { text[used++] = character; continue; }
        character = *reader->cursor++;
        switch (character) {
            case L'b': text[used++] = L'\b'; break;
            case L'f': text[used++] = L'\f'; break;
            case L'n': text[used++] = L'\n'; break;
            case L'r': text[used++] = L'\r'; break;
            case L't': text[used++] = L'\t'; break;
            case L'u': {
                unsigned value = 0;
                for (int i = 0; i < 4; ++i) {
                    int digit = hex_digit(reader->cursor[i]);
                    if (digit < 0) { free(text); reader->failed = 1; return NULL; }
                    value = value * 16 + (unsigned)digit;
                }
                reader->cursor += 4;
                /* \uXXXX is six source characters and one output unit, so `length` is never exceeded. */
                text[used++] = (wchar_t)value;
                break;
            }
            default: text[used++] = character; break;   /* \" \\ \/ */
        }
    }
    ++reader->cursor;
    text[used] = 0;
    return text;
}

static JsonValue *read_value(Reader *reader, int depth);

static JsonValue *new_value(Reader *reader, JsonType type) {
    JsonValue *value = calloc(1, sizeof(*value));
    if (!value) reader->failed = 1;
    else value->type = type;
    return value;
}

static JsonValue *read_container(Reader *reader, int depth, int is_object) {
    JsonValue *container = new_value(reader, is_object ? JSON_OBJECT : JSON_ARRAY);
    if (!container) return NULL;
    wchar_t closing = is_object ? L'}' : L']';
    ++reader->cursor;
    skip_space(reader);
    JsonValue **tail = &container->child;
    if (*reader->cursor == closing) { ++reader->cursor; return container; }
    for (;;) {
        wchar_t *key = NULL;
        skip_space(reader);
        if (is_object) {
            key = read_string(reader);
            skip_space(reader);
            if (reader->failed || *reader->cursor != L':') { free(key); reader->failed = 1; break; }
            ++reader->cursor;
        }
        JsonValue *item = read_value(reader, depth + 1);
        if (!item) { free(key); reader->failed = 1; break; }
        item->key = key;
        *tail = item;
        tail = &item->next;
        ++container->count;
        skip_space(reader);
        if (*reader->cursor == L',') { ++reader->cursor; continue; }
        if (*reader->cursor == closing) { ++reader->cursor; return container; }
        reader->failed = 1;
        break;
    }
    json_free(container);
    return NULL;
}

static JsonValue *read_value(Reader *reader, int depth) {
    if (depth > JSON_MAX_DEPTH) { reader->failed = 1; return NULL; }
    skip_space(reader);
    wchar_t character = *reader->cursor;
    if (character == L'{') return read_container(reader, depth, 1);
    if (character == L'[') return read_container(reader, depth, 0);
    if (character == L'"') {
        wchar_t *text = read_string(reader);
        if (!text) return NULL;
        JsonValue *value = new_value(reader, JSON_STRING);
        if (!value) { free(text); return NULL; }
        value->string = text;
        return value;
    }
    if (!wcsncmp(reader->cursor, L"true", 4)) {
        reader->cursor += 4;
        JsonValue *value = new_value(reader, JSON_BOOL);
        if (value) value->number = 1;
        return value;
    }
    if (!wcsncmp(reader->cursor, L"false", 5)) { reader->cursor += 5; return new_value(reader, JSON_BOOL); }
    if (!wcsncmp(reader->cursor, L"null", 4)) { reader->cursor += 4; return new_value(reader, JSON_NULL); }
    if (character == L'-' || (character >= L'0' && character <= L'9')) {
        wchar_t *end = NULL;
        double number = wcstod(reader->cursor, &end);
        if (end == reader->cursor) { reader->failed = 1; return NULL; }
        reader->cursor = end;
        JsonValue *value = new_value(reader, JSON_NUMBER);
        if (value) value->number = number;
        return value;
    }
    reader->failed = 1;
    return NULL;
}

JsonValue *json_parse(const wchar_t *text) {
    if (!text) return NULL;
    Reader reader = { text, 0 };
    JsonValue *root = read_value(&reader, 0);
    if (root) skip_space(&reader);
    if (!root || reader.failed || *reader.cursor) { json_free(root); return NULL; }
    return root;
}

void json_free(JsonValue *value) {
    while (value) {
        JsonValue *next = value->next;
        json_free(value->child);
        free(value->string);
        free(value->key);
        free(value);
        value = next;
    }
}

const JsonValue *json_member(const JsonValue *object, const wchar_t *key) {
    if (!object || object->type != JSON_OBJECT) return NULL;
    for (const JsonValue *member = object->child; member; member = member->next) {
        if (member->key && !wcscmp(member->key, key)) return member;
    }
    return NULL;
}

const JsonValue *json_item(const JsonValue *array, int index) {
    if (!array || array->type != JSON_ARRAY || index < 0) return NULL;
    const JsonValue *item = array->child;
    while (item && index-- > 0) item = item->next;
    return item;
}

const wchar_t *json_text(const JsonValue *object, const wchar_t *key, const wchar_t *fallback) {
    const JsonValue *value = json_member(object, key);
    return value && value->type == JSON_STRING ? value->string : fallback;
}

double json_number(const JsonValue *object, const wchar_t *key, double fallback) {
    const JsonValue *value = json_member(object, key);
    return value && (value->type == JSON_NUMBER || value->type == JSON_BOOL) ? value->number : fallback;
}

int json_flag(const JsonValue *object, const wchar_t *key, int fallback) {
    const JsonValue *value = json_member(object, key);
    if (!value) return fallback;
    if (value->type == JSON_BOOL || value->type == JSON_NUMBER) return value->number != 0;
    return fallback;
}

/* ---------------------------------------------------------------- writer */

static int reserve(JsonOut *out, size_t extra) {
    if (out->failed) return 0;
    if (out->length + extra + 1 <= out->capacity) return 1;
    size_t capacity = out->capacity ? out->capacity : 1024;
    while (capacity < out->length + extra + 1) capacity *= 2;
    wchar_t *grown = realloc(out->data, capacity * sizeof(wchar_t));
    if (!grown) { out->failed = 1; return 0; }
    out->data = grown;
    out->capacity = capacity;
    return 1;
}

static void put(JsonOut *out, const wchar_t *text) {
    size_t length = wcslen(text);
    if (!reserve(out, length)) return;
    wmemcpy(out->data + out->length, text, length);
    out->length += length;
    out->data[out->length] = 0;
}

/* Emits the separating comma for the next value in the current container. */
static void separate(JsonOut *out) {
    if (out->depth <= 0) return;
    if (out->first[out->depth]) out->first[out->depth] = 0;
    else put(out, L",");
}

void jo_init(JsonOut *out) { memset(out, 0, sizeof(*out)); }

void jo_release(JsonOut *out) { free(out->data); memset(out, 0, sizeof(*out)); }

wchar_t *jo_take(JsonOut *out) {
    if (out->failed || !out->data) { jo_release(out); return NULL; }
    wchar_t *text = out->data;
    memset(out, 0, sizeof(*out));
    return text;
}

static void open_container(JsonOut *out, const wchar_t *bracket) {
    separate(out);
    put(out, bracket);
    if (out->depth + 1 < (int)sizeof(out->first)) out->first[++out->depth] = 1;
    else out->failed = 1;
}

static void close_container(JsonOut *out, const wchar_t *bracket) {
    put(out, bracket);
    if (out->depth > 0) --out->depth;
}

void jo_begin_object(JsonOut *out) { open_container(out, L"{"); }
void jo_end_object(JsonOut *out) { close_container(out, L"}"); }
void jo_begin_array(JsonOut *out) { open_container(out, L"["); }
void jo_end_array(JsonOut *out) { close_container(out, L"]"); }

static void put_quoted(JsonOut *out, const wchar_t *text) {
    if (!text) text = L"";
    size_t length = wcslen(text);
    if (!reserve(out, length * 6 + 2)) return;
    wchar_t *cursor = out->data + out->length;
    *cursor++ = L'"';
    for (size_t i = 0; i < length; ++i) {
        wchar_t character = text[i];
        if (character == L'"' || character == L'\\') { *cursor++ = L'\\'; *cursor++ = character; }
        else if (character == L'\n') { *cursor++ = L'\\'; *cursor++ = L'n'; }
        else if (character == L'\r') { *cursor++ = L'\\'; *cursor++ = L'r'; }
        else if (character == L'\t') { *cursor++ = L'\\'; *cursor++ = L't'; }
        else if (character < 0x20 || character == 0x2028 || character == 0x2029) {
            cursor += swprintf(cursor, 7, L"\\u%04x", (unsigned)character);
        } else *cursor++ = character;
    }
    *cursor++ = L'"';
    *cursor = 0;
    out->length = (size_t)(cursor - out->data);
}

void jo_key(JsonOut *out, const wchar_t *key) {
    separate(out);
    put_quoted(out, key);
    put(out, L":");
    /* The value that follows must not emit another comma. */
    if (out->depth > 0) out->first[out->depth] = 1;
}

void jo_string(JsonOut *out, const wchar_t *text) { separate(out); put_quoted(out, text); }

void jo_string_utf8(JsonOut *out, const char *text) {
    wchar_t wide[1024];
    if (!text || !MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 1024)) wide[0] = 0;
    jo_string(out, wide);
}

void jo_number(JsonOut *out, double value) {
    wchar_t text[64];
    if (!isfinite(value)) value = 0;
    swprintf(text, 64, L"%.3f", value);
    separate(out);
    put(out, text);
}

void jo_u64(JsonOut *out, uint64_t value) {
    wchar_t text[32];
    swprintf(text, 32, L"%llu", (unsigned long long)value);
    separate(out);
    put(out, text);
}

void jo_int(JsonOut *out, long long value) {
    wchar_t text[32];
    swprintf(text, 32, L"%lld", value);
    separate(out);
    put(out, text);
}

void jo_bool(JsonOut *out, int value) { separate(out); put(out, value ? L"true" : L"false"); }
void jo_null(JsonOut *out) { separate(out); put(out, L"null"); }

void jo_kstring(JsonOut *out, const wchar_t *key, const wchar_t *text) { jo_key(out, key); jo_string(out, text); }
void jo_kint(JsonOut *out, const wchar_t *key, long long value) { jo_key(out, key); jo_int(out, value); }
void jo_ku64(JsonOut *out, const wchar_t *key, uint64_t value) { jo_key(out, key); jo_u64(out, value); }
void jo_knumber(JsonOut *out, const wchar_t *key, double value) { jo_key(out, key); jo_number(out, value); }
void jo_kbool(JsonOut *out, const wchar_t *key, int value) { jo_key(out, key); jo_bool(out, value); }

/* ---------------------------------------------------------------- base64 */

unsigned char *base64_decode(const wchar_t *text, size_t *size) {
    if (!text || !size) return NULL;
    size_t length = wcslen(text);
    unsigned char *bytes = malloc(length / 4 * 3 + 4);
    if (!bytes) return NULL;
    size_t used = 0;
    unsigned accumulator = 0;
    int bits = 0;
    for (size_t i = 0; i < length; ++i) {
        wchar_t character = text[i];
        int value;
        if (character >= L'A' && character <= L'Z') value = character - L'A';
        else if (character >= L'a' && character <= L'z') value = character - L'a' + 26;
        else if (character >= L'0' && character <= L'9') value = character - L'0' + 52;
        else if (character == L'+' || character == L'-') value = 62;
        else if (character == L'/' || character == L'_') value = 63;
        else if (character == L'=' || character == L'\r' || character == L'\n' || character == L' ') continue;
        else { free(bytes); return NULL; }
        accumulator = (accumulator << 6) | (unsigned)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes[used++] = (unsigned char)(accumulator >> bits);
            accumulator &= (1u << bits) - 1u;
        }
    }
    *size = used;
    return bytes;
}
