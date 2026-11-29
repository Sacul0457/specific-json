#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <stdbool.h>


#define PY311_PLUS (PY_VERSION_HEX >= 0x030b0000)
#define PY312_PLUS (PY_VERSION_HEX >= 0x030c0000)
#define PY313_PLUS (PY_VERSION_HEX >= 0x030d0000)
#define PY314_PLUS (PY_VERSION_HEX >= 0x030e0000)
#define PY315_PLUS (PY_VERSION_HEX >= 0x030f0000)

#define IS_DIGIT(c) ((c) >= '0' && (c) <= '9')


typedef enum {
    JS_TOKEN_KEY,
    JS_TOKEN_INDEX,
} TokenType;

typedef struct {
    TokenType tp;
    union
    {
        struct {
            char *data;
            size_t length;
        } key;

        Py_ssize_t index;
    };
} PathToken;

typedef struct {
    PathToken *tokens;
    size_t size;
    size_t curr_index;
} JsonPath;

typedef struct {
    char *string;
    size_t size;
    size_t capacity;
} JsonStr; // not null terminated

typedef struct {
    const char *pos;
    const char *end;
    JsonPath *path; // may or may not be NULL
    JsonStr *string_buffer;
} DecoderState;


// Inspired by: https://github.com/msgspec/msgspec/blob/main/src/msgspec/_core.c#L17862 && https://github.com/msgspec/msgspec/blob/main/src/msgspec/_core.c#L159
#define REPEAT8(x) { x(0) x(1) x(2) x(3) x(4) x(5) x(6) x(7) }
#define CHECK_ASCII_BYTE(i)                                         \
    do {                                                            \
        const unsigned char c = (unsigned char)state->pos[(i)];     \
        if (c == '"') {                                             \
            state->pos += (i);                                      \
            goto done;                                              \
        }                                                           \
        else if (c > 0x7F) {                                        \
            is_ascii = false;                                       \
        }                                                           \
        else if (c == '\\') {                                       \
            state->pos += (i);                                      \
            HANDLE_ESCAPE();                                        \
        }                                                           \
        else if (c < 0x20) {                                        \
            goto invalid_ctrl_char;                                 \
        }                                                           \
    } while (0);

#define CHECK_ASCII_BYTE_WHEN_SKIPPING(i)                           \
    do {                                                            \
        const unsigned char c = (unsigned char)state->pos[(i)];     \
        if (c == '"') {                                             \
            state->pos += (i);                                      \
            goto no_escaped;                                        \
        }                                                           \
        else if (c > 0x7F) {                                        \
            const char *next = validate_nonascii(                   \
                state->pos + (i), state->end);                      \
            if (next == NULL) {                                     \
                PyErr_SetString(PyExc_ValueError, "Invalid UTF-8"); \
                return false;                                       \
            }                                                       \
            state->pos = next;                                      \
            goto restart_scan;                                      \
        }                                                           \
        else if (c == '\\') {                                       \
            state->pos += (i);                                      \
            goto escaped;                                           \
        }                                                           \
        else if (c < 0x20) {                                        \
            goto invalid_ctrl_char;                                 \
        }                                                           \
    } while (0);


#define HANDLE_ESCAPE()             \
    do {                            \
        size_t char_count = 0;      \
        size_t bytes_size = 0;      \
        char bytes[12];             \
        if (!get_escape_byte(state, bytes, &bytes_size, &char_count, &is_ascii)) {      \
            return NULL;            \
        }                           \
        const size_t copy_size = state->pos - last_escaped_ptr - char_count;            \
        if (!json_str_extend_from(state->string_buffer, last_escaped_ptr, copy_size)) { \
            return NULL;            \
        }                           \
        if (!json_str_extend_from(state->string_buffer, bytes, bytes_size)) {           \
            return NULL;            \
        }                           \
        last_escaped_ptr = state->pos;                                                  \
        goto restart_scan;          \
    } while (0)



// disclaimer: The core of this function was mostly written by ChatGPT - Just look at it...
static inline const char *
validate_nonascii(const char *p, const char *end)
{
    while (p < end) {
        unsigned char c = *p;
        p++;

        if (c < 0x80) {
            // return when we encounter ASCII
            return p - 1;
        }

        uint32_t cp;
        uint32_t min;
        size_t n;

        if (c >= 0xC2 && c <= 0xDF) {
            cp = c & 0x1F;
            min = 0x80;
            n = 1;
        }
        else if (c >= 0xE0 && c <= 0xEF) {
            cp = c & 0x0F;
            min = 0x800;
            n = 2;
        }
        else if (c >= 0xF0 && c <= 0xF4) {
            cp = c & 0x07;
            min = 0x10000;
            n = 3;
        }
        else {
            return NULL;
        }

        if ((size_t)(end - p) < n) {
            return NULL;
        }

        while (n--) {
            c = *p;
            if ((c & 0xC0) != 0x80) {
                return NULL;
            }

            cp = (cp << 6) | (c & 0x3F);
            p++;
        }

        if (cp < min || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            return NULL;
        }
    }
    return p;
}


static inline bool
validate_escape(const unsigned char **string_ptr, const unsigned char *end)
{
    assert(string_ptr != NULL && *string_ptr != NULL);

    if (*string_ptr >= end) {
        return false;
    }

    (*string_ptr)++; // skip '\'
    const unsigned char c = **string_ptr;

    switch (c) {
        case '"':
        case '\\':
        case '/':
        case 'b':
        case 'f':
        case 'n':
        case 'r':
        case 't':
            (*string_ptr)++;
            return true;

        case 'u':
            const int offset = 4;
            if (end - *string_ptr < offset) {
                return false;
            }

            for (int i = 0; i < offset; i++) {
                unsigned char x = (*string_ptr)[i];

                if (!((x >= '0' && x <= '9') ||
                      (x >= 'a' && x <= 'f') ||
                      (x >= 'A' && x <= 'F'))) {
                    return false;
                }
            }

            (*string_ptr) += offset;
            return true;

        default:
            return false;
    }
}

// bytes is the output buffer
// bytes_size is the size of output buffer
// char_count is the number of bytes/chars the escape is in the input buffer
// is_ascii by default is 'true', set to 'false' where applicable.
static inline bool
get_escape_byte(DecoderState *state, char *bytes, size_t *bytes_size, size_t *char_count, bool *is_ascii)
{
    assert(state != NULL && bytes != NULL && bytes_size != NULL && char_count != NULL);
    if (state->pos >= state->end) {
        return false;
    }

    state->pos++; // skip '\'
    const unsigned char c = *state->pos;

    // non unicode will have these values
    *char_count = 2;
    *bytes_size = 1;

    switch (c) {
        case '"':
            bytes[0] = '"';
            break;
        case '\\':
            bytes[0] = '\\';
            break;
        case '/':
            bytes[0] = '/';
            break;
        case 'b':
            bytes[0] = '\b';
            break;
        case 'f':
            bytes[0] = '\f';
            break;
        case 'n':
            bytes[0] = '\n';
            break;
        case 'r':
            bytes[0] = '\r';
            break;
        case 't':
            bytes[0] = '\t';
            break;
        
        // unicode handling :(
        // core logic mostly done by GPT cuz unicode suckss
        case 'u': {
            if (state->end - state->pos < 4) {
                PyErr_Format(PyExc_ValueError, "Invalid escape sequence: %c", *state->pos);
                return false;
            }

            uint32_t cp = 0;

            // Parse the four hexadecimal digits.
            for (int i = 0; i < 4; i++) {

                char c = *++state->pos;

                cp <<= 4;

                if (c >= '0' && c <= '9') {
                    cp |= c - '0';
                }
                else if (c >= 'a' && c <= 'f') {
                    cp |= c - 'a' + 10;
                }
                else if (c >= 'A' && c <= 'F') {
                    cp |= c - 'A' + 10;
                }
                else {
                    PyErr_Format(PyExc_ValueError, "Invalid escape sequence: %c", *state->pos);
                    return false;
                }
            }

            // Handle UTF-16 surrogate pairs.
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                // Expect another \uXXXX escape.
                if (state->pos[1] != '\\' || state->pos[2] != 'u') {
                    PyErr_Format(PyExc_ValueError, "Invalid surrogate pair: %c", *state->pos);
                    return false;
                }

                state->pos += 2;

                uint32_t low = 0;

                for (int i = 0; i < 4; i++) {
                    char c = *++state->pos;

                    low <<= 4;

                    if (c >= '0' && c <= '9') {
                        low |= c - '0';
                    }
                    else if (c >= 'a' && c <= 'f') {
                        low |= c - 'a' + 10;
                    }
                    else if (c >= 'A' && c <= 'F') {
                        low |= c - 'A' + 10;
                    }
                    else {
                        PyErr_Format(PyExc_ValueError, "Invalid escape sequence: %c", *state->pos);
                        return false;
                    }
                }

                if (low < 0xDC00 || low > 0xDFFF) {
                    PyErr_Format(PyExc_ValueError, "Invalid surrogate pair: %c", *state->pos);
                    return false;
                }

                cp = 0x10000
                + ((cp - 0xD800) << 10)
                + (low - 0xDC00);

                *char_count = 12; // two unicodes
            }
            else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    PyErr_Format(PyExc_ValueError, "Unpaired low surrogate pair: %c", *state->pos);
                    return false;
            }
            else {
                *char_count = 6;
            }

            // Encode the code point as UTF-8.
            if (cp <= 0x7F) {
                // ascii
                *bytes++ = (char)cp;
                *bytes_size = 1;
                break;
            }
            
            // non ascii
            *is_ascii = false;
            if (cp <= 0x7FF) {
                *bytes++ = (char)(0xC0 | (cp >> 6));
                *bytes++ = (char)(0x80 | (cp & 0x3F));
                *bytes_size = 2;
            }
            else if (cp <= 0xFFFF) {
                *bytes++ = (char)(0xE0 | (cp >> 12));
                *bytes++ = (char)(0x80 | ((cp >> 6) & 0x3F));
                *bytes++ = (char)(0x80 | (cp & 0x3F));
                *bytes_size = 3;
            }
            else {
                *bytes++ = (char)(0xF0 | (cp >> 18));
                *bytes++ = (char)(0x80 | ((cp >> 12) & 0x3F));
                *bytes++ = (char)(0x80 | ((cp >> 6) & 0x3F));
                *bytes++ = (char)(0x80 | (cp & 0x3F));
                *bytes_size = 4;
            }

            break;
        }

        default:
            PyErr_Format(PyExc_ValueError, "Encountered an invalid escape character: %c", *state->pos);
            return false;
    }

    state->pos++;
    return true;
}



#define JSON_STR_INITIAL_CAPACITY 8

static inline JsonStr *
json_str_init()
{
    JsonStr *string_obj = PyMem_Malloc(sizeof(JsonStr));
    if (string_obj == NULL) {
        return NULL;
    }

    char *raw_string = PyMem_Malloc(JSON_STR_INITIAL_CAPACITY);
    if (raw_string == NULL) {
        PyMem_Free(string_obj);
        return NULL;
    }

    string_obj->string = raw_string;
    string_obj->capacity = JSON_STR_INITIAL_CAPACITY;
    string_obj->size = 0;
    return string_obj;

}

static inline bool
json_str_resize(JsonStr *string_obj, const size_t new_capacity)
{
    char *new_raw_string = PyMem_Realloc(string_obj->string, new_capacity);
    if (new_raw_string == NULL) {
        return false;
    }

    string_obj->string = new_raw_string;
    string_obj->capacity = new_capacity;
    return true;
}



static inline bool
json_str_append(JsonStr *string_obj, const unsigned char byte)
{
    if (string_obj == NULL) {
        return false;
    }

    if (string_obj->size == string_obj->capacity) {
        if (!json_str_resize(string_obj, string_obj->capacity * 2)) {
            return false;
        }
    }

    string_obj->string[string_obj->size] = byte;
    string_obj->size++;
    return true;
}

static inline bool
json_str_extend_from(JsonStr *string_obj, const char *buffer, const size_t size)
{

    const size_t min_capacity = string_obj->size + size;
    if (min_capacity > string_obj->capacity) {
        if (!json_str_resize(string_obj, min_capacity)) {
            return false;
        }
    }

    if (size == 1) {
        string_obj->string[string_obj->size] = *buffer;
    }
    else {
        memcpy(string_obj->string + string_obj->size, buffer, size);
    }

    string_obj->size = min_capacity;
    return true;
}



static inline void
json_str_destroy(JsonStr *string_obj)
{
    if (string_obj == NULL) {
        return;
    }

    PyMem_Free(string_obj->string);
    PyMem_Free(string_obj);
}




#define KEY_MAX_LENGTH 32
#define KEY_CACHE_SIZE 64
static PyObject *dict_key_cache[KEY_CACHE_SIZE]; // store keys that are less than 32 in size/length

static inline uint64_t
keycache_hash_bytes(const char *data, Py_ssize_t length)
{
    uint64_t hash = 14695981039346656037ULL;

    while (length--) {
        hash ^= (unsigned char)*data++;
        hash *= 1099511628211ULL;
    }

    return hash;
}


static inline PyObject *
Unc_object_from_ascii_nonascii_nonescape_string(const char *string, const Py_ssize_t length, const bool is_ascii)
{
    PyObject *key = NULL;
    if (is_ascii) {
        key = PyUnicode_New(length, 127);
        if (key == NULL) {
            return NULL;
        }
        memcpy(PyUnicode_1BYTE_DATA(key), string, length);
    }
    else {
        key = PyUnicode_DecodeUTF8(string, length, "strict");
    }
    return key;
}


static size_t keycache_hits = 0;
static size_t keycache_misses = 0;
static size_t keycache_collisions = 0;

// returns the already inserted key if applicable
// else the newly created key
static inline PyObject *
keycache_insert(const char *string, const Py_ssize_t length, const bool is_ascii)
{
    assert(string != NULL && length >= 0);

    PyObject *key = NULL;
    if (length > KEY_MAX_LENGTH) {
        return Unc_object_from_ascii_nonascii_nonescape_string(string, length, is_ascii);
    }


    const uint64_t hash = keycache_hash_bytes(string, length);
    const uint32_t index = hash & (KEY_CACHE_SIZE - 1);

    PyObject *inital_entry = dict_key_cache[index];
    if (inital_entry != NULL) {
        Py_ssize_t cached_length;
        const char *cached = PyUnicode_AsUTF8AndSize(inital_entry, &cached_length);
        if (cached == NULL) {
            PyErr_SetString(PyExc_MemoryError, "Could not get string");
            return NULL;
        }
        if (length == cached_length && memcmp(cached, string, (size_t)length) == 0) {
            keycache_hits++;
            Py_INCREF(inital_entry);
            return inital_entry;
        }
        keycache_collisions++;
    }
    else {
        keycache_misses++;
    }


    key = Unc_object_from_ascii_nonascii_nonescape_string(string, length, is_ascii);
    if (key == NULL) {
        return NULL;
    }
    Py_CLEAR(inital_entry);
    dict_key_cache[index] = key;
    Py_INCREF(key);

    return key;
}

static inline void
keycache_clear()
{
    for (int i = 0; i < KEY_CACHE_SIZE; i++) {
        PyObject *key = dict_key_cache[i];
        if (key != NULL && Py_REFCNT(key) == 1) {
            dict_key_cache[i] = NULL;
            Py_DECREF(key);
        }
    }
}

static inline bool
is_valid_number_keyword_delimiter(const char *p, const char *end)
{
    if (p >= end) {
        return true;
    }

    switch (*p) {
        case ' ':
        case '\n':
        case '\t':
        case '\r':
        case ',':
        case ']':
        case '}':
            return true;
        default:
            return false;
    }
}


static inline PyObject *decode_json_value(DecoderState *state);
static inline bool skip_value(DecoderState *state);


static inline bool
skip_whitespaces(DecoderState *state, unsigned char *c)
{
    while (state->pos < state->end) {
        const unsigned char curr_char = *state->pos;
        if (curr_char == ' ' || curr_char == '\n' || curr_char == '\t' || curr_char == '\r') {
            state->pos++;
        }
        else {
            *c = curr_char;
            return true;
        }
    }

    PyErr_SetString(PyExc_ValueError, "Reached end of buffer");
    return false;
}

static inline bool
skip_string(DecoderState *state)
{
    assert(state);
    state->pos++;  // Skip opening quote.


restart_scan:
    while (state->end - state->pos >= 8) {
        REPEAT8(CHECK_ASCII_BYTE_WHEN_SKIPPING);
        state->pos += 8;
    }

    // Handle remaining bytes.
    while (state->pos < state->end) {
        CHECK_ASCII_BYTE_WHEN_SKIPPING(0);
        state->pos++;
    }

    PyErr_SetString(PyExc_ValueError, "String is not closed");
    return false;

no_escaped:
    state->pos++; // skip closing quote
    return true;

escaped:
    if (!validate_escape((const unsigned char **)&state->pos, (const unsigned char *)state->end)) {
        PyErr_Format(PyExc_ValueError, "Encountered an invlalid escape character: %.200s", state->pos);
        return false;
    }
    goto restart_scan;

invalid_ctrl_char:
    PyErr_SetString(PyExc_ValueError, "Invalid control character in string");
    return false;
}


static inline bool
skip_int_or_float(DecoderState *state)
{
    if (*state->pos == '-') {
        state->pos++;
    }

    while (state->pos < state->end) {
        const unsigned char curr_char = *state->pos;
        if (!IS_DIGIT(curr_char) && curr_char != '.' && curr_char != 'e' && curr_char != 'E') {
            if (!is_valid_number_keyword_delimiter(state->pos, state->end)) {
                PyErr_Format(PyExc_ValueError, "Invalid number delimited '%c'", *state->pos);
                return false;
            }
            return true;
        }
        state->pos++;
    }

    PyErr_SetString(PyExc_ValueError, "Reached end of buffer");
    return false;
}


static inline bool
skip_bool_null(DecoderState *state, const char *to_skip, const int length)
{

    if (state->end - state->pos >= length && memcmp(state->pos, to_skip, length) == 0) {
        state->pos += length;
        if (!is_valid_number_keyword_delimiter(state->pos, state->end)) {
            PyErr_Format(PyExc_ValueError, "Invalid keyword delimited '%c'", *state->pos);
            return false;
        }
        return true;
    }

    PyErr_Format(PyExc_ValueError, "Expected '%s', got '%c...' instead ", to_skip, *state->pos);
    return false;
}


static inline bool
skip_list(DecoderState *state)
{
    state->pos++; // skip '['
    bool first = true;
    unsigned char c;
    while (state->pos < state->end) {
        if (!skip_whitespaces(state, &c)) {
            return false;
        }
        if (c == ']') {
            state->pos++;
            return true;
        }
        else if (c == ',' && !first) {
            state->pos++;
            if (!skip_whitespaces(state, &c)) {
                return false;
            }
        }
        else if (first) {
            first = false;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected ',' or ']', got '%c' instead", c);
            return false;
        }
    
        /* Skip value */
        if (!skip_value(state)) {
            return false;
        }
    }

    PyErr_SetString(PyExc_ValueError, "Array is not closed");
    return false;
}


static inline bool
skip_dict(DecoderState *state)
{
    state->pos++; // skip '{'
    bool first = true;
    unsigned char c;
    while (state->pos < state->end) {
        if (!skip_whitespaces(state, &c)) {
            return false;
        }
        if (c == '}') {
            state->pos++;
            return true;
        }
        else if (c == ',' && !first) {
            state->pos++;
            if (!skip_whitespaces(state, &c)) {
                return false;
            }
        }
        else if (first) {
            first = false;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected ',' or '}', got '%c' instead", c);
            return false;
        }

        /* Skip key */
        if (c == '"') {
            if (!skip_string(state)) {
                return false;
            }
        }
        else if (c == '}') {
            PyErr_SetString(PyExc_ValueError, "Trailing comma");
            return false;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected '\"', got '%c' instead", c);
            return false;
        }

        // Parse colon
        if (!skip_whitespaces(state, &c)) {
            return false;
        }
        if (c != ':') {
            PyErr_Format(PyExc_ValueError, "Expected ':', got '%c' instead", c);
            return false;
        }
        state->pos++;
        if (!skip_whitespaces(state, &c)) {
            return false;
        }

        if (!skip_value(state)) {
            return false;
        }
    }

    PyErr_SetString(PyExc_ValueError, "Object is not closed");
    return false;
}


static inline bool
skip_value(DecoderState *state)
{
    int length = 0;
    char *to_skip = NULL;
    switch (*state->pos)
    {
        case '"':
            return skip_string(state);
        case '{':
            return skip_dict(state);
        case '[':
            return skip_list(state);
        
        case '-':
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
            return skip_int_or_float(state);

        case 't':
            length = 4;
            to_skip = "true";
            break;

        case 'f':
            length = 5;
            to_skip = "false";
            break;

        case 'n':
            length = 4;
            to_skip = "null";
            break;

        default:
            PyErr_Format(PyExc_ValueError, "(Skip Value): Unexpected character '%c'", *state->pos);
            return false;
    }

    return skip_bool_null(state, to_skip, length);
}

// search through a dict to match the token string key
static inline PyObject *
dict_get_string(DecoderState *state, const PathToken *token, const bool decode, bool *err)
{
    state->pos++; // skip '{'
    unsigned char x;
    while (1) {
        if (!skip_whitespaces(state, &x)) {
            goto error;
        }

        if (x == '}') {
            goto key_error;
        }
        else if (x != '"') {
            state->pos++;
            continue;
        }

        state->pos++; // skip staring quote
        const char *start = state->pos;

restart_scan:
        while (state->end - state->pos >= 8) {
            REPEAT8(CHECK_ASCII_BYTE_WHEN_SKIPPING);
            state->pos += 8;
        }

        /* Handle remaining bytes. */
        while (state->pos < state->end) {
            CHECK_ASCII_BYTE_WHEN_SKIPPING(0);
            state->pos++;
        }

        PyErr_SetString(PyExc_ValueError, "String is not closed");
        return NULL;

no_escaped:
        const size_t length = state->pos - start;
        state->pos++; // skip closing quote

        if (!skip_whitespaces(state, &x)) {
            goto error;
        }

        if (x != ':') {
            PyErr_Format(PyExc_ValueError, "Expected ':', got '%c' instead", x);
            goto error;
        }
        state->pos++; // skip ':'

        if (!skip_whitespaces(state, &x)) {
            goto error;
        }

        if (length == token->key.length && memcmp(start, token->key.data, length) == 0) {
            state->path->curr_index++;
            if (decode) {
                PyObject *res = decode_json_value(state);
                // we don't have to set err here
                return res;
            }
            else {
                *err = true;
                return NULL;
            }
        }
        else if (!skip_value(state)) {
            goto error;
        }
    }

escaped:
    if (!validate_escape((const unsigned char **)&state->pos, (const unsigned char *)state->end)) {
        PyErr_Format(PyExc_ValueError, "Encountered an invlalid escape character: %.200s", state->pos);
        return NULL;
    }
    goto restart_scan;

key_error:
    *err = false;
    char token_buffer[51];
    const size_t length = Py_MIN(token->key.length, 50);
    memcpy(token_buffer, token->key.data, length);
    token_buffer[length] = '\0';
    PyErr_Format(PyExc_KeyError, "%s", token_buffer);
    return NULL;

invalid_ctrl_char:
    PyErr_SetString(PyExc_ValueError, "Invalid control character in string");
    return NULL;

error:
    *err = false;
    return NULL;
}

// search through a list to match the index
static inline PyObject *
list_get_index(DecoderState *state, const Py_ssize_t index_to_match, const bool decode, bool *err)
{
    bool first = true;
    size_t curr_index = 0;
    unsigned char c;
    state->pos++; // skip '['
    while (state->pos < state->end) {
        if (!skip_whitespaces(state, &c)) {
            *err = false;
            return NULL;
        }

        if (c == ']') {
            goto index_error;
        }
        else if (c == ',' && !first) {
            state->pos++;
            if (!skip_whitespaces(state, &c)) {
                *err = false;
                return NULL;
            }
        }
        else if (first) {
            first = false;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected ',' or ']', got '%c' instead", c);
            return NULL;
        }

        if (c == ']') {
            PyErr_SetString(PyExc_ValueError, "Trailing comma");
            *err = false;
            return NULL;
        }


        if (curr_index == index_to_match) {
            if (decode) {
                PyObject *res = decode_json_value(state);
                // err is not used when decoded
                return res;
            }
            else {
                *err = true;
                return NULL;
            }

        }
        else {
            if (!skip_value(state)) {
                *err = false;
                return NULL;
            }
        }

        curr_index++;
    }


    *err = false;
    PyErr_SetString(PyExc_ValueError, "Array is not closed");
    return NULL;

index_error:
    *err = false;
    PyErr_Format(PyExc_IndexError, "Index %zd out of range", index_to_match);
    return NULL;
}


static inline const char *
string_get_start_and_length(DecoderState *state, const char *string_start, const char *last_escaped_ptr, size_t *length)
{
    assert(state != NULL && string_start != NULL && length != NULL);
    if (state->string_buffer->size == 0) {
        *length = state->pos - string_start;
        return string_start;
    }
    else {
        const size_t copy_size = state->pos - last_escaped_ptr;
        if (copy_size > 0) {
            if (!json_str_extend_from(state->string_buffer, last_escaped_ptr, copy_size)) {
                return NULL;
            }
        }

        *length = state->string_buffer->size;
        return state->string_buffer->string;
    }
}


// uses the cache
static inline PyObject *
parse_string_key(DecoderState *state)
{
    assert(state != NULL);

    state->pos++;  // Skip opening quote.
    const char *start = state->pos;
    const char *last_escaped_ptr = start;
    bool is_ascii = true;


restart_scan:
    while (state->end - state->pos >= 8) {
        REPEAT8(CHECK_ASCII_BYTE);
        state->pos += 8;
    }

    /* Handle remaining bytes. */
    while (state->pos < state->end) {
        CHECK_ASCII_BYTE(0);
        state->pos++;
    }

    PyErr_SetString(PyExc_ValueError, "String is not closed");
    return NULL;

done:
    size_t length = 0;
    start = string_get_start_and_length(state, start, last_escaped_ptr, &length);
    if (start == NULL) {
        return NULL;
    }

    PyObject *ret = keycache_insert(start, length, is_ascii);
    if (ret == NULL) {
        return NULL;
    }

    state->pos++;

    state->string_buffer->size = 0; // reset size but do not reset the string and capacity, so that it can be reused.
    return ret;

invalid_ctrl_char:
    PyErr_SetString(PyExc_ValueError, "Invalid control character in string");
    return NULL;
}

static inline PyObject *
parse_string_value(DecoderState *state)
{
    assert(state);

    state->pos++;  // Skip opening quote.
    const char *start = state->pos;
    const char *last_escaped_ptr = start;

    bool is_ascii = true;

restart_scan:
    while (state->end - state->pos >= 8) {
        REPEAT8(CHECK_ASCII_BYTE);
        state->pos += 8;
    }

    // Handle remaining bytes
    while (state->pos < state->end) {
        CHECK_ASCII_BYTE(0);
        state->pos++;
    }

    PyErr_SetString(PyExc_ValueError, "String is not closed");
    return NULL;

done:
    size_t length = 0;
    start = string_get_start_and_length(state, start, last_escaped_ptr, &length);
    if (start == NULL) {
        return NULL;
    }

    PyObject *ret  = Unc_object_from_ascii_nonascii_nonescape_string(start, length, is_ascii);
    if (ret == NULL) {
        return NULL;
    }
    state->pos++;

    state->string_buffer->size = 0; // reset size but do not reset the string and capacity, so that it can be reused.
    return ret;

invalid_ctrl_char:
    PyErr_SetString(PyExc_ValueError, "Invalid control character in string");
    return NULL;
}


// -1 for error
// 0 for non (u)int64
// 1 for int64_t
// 2 for uint64_t
static inline int
parse_int64(DecoderState *state, int64_t *i64, uint64_t *u64, char **new_pos)
{
    bool negative = false;
    const char *p = state->pos;
    const char *end = state->end;
    uint64_t value = 0;
    unsigned char c = 0;


    assert(p < end);

    if (*p == '-') {
        negative = true;
        p++;

        if (p >= end) {
            PyErr_SetString(PyExc_ValueError, "Invalid number '-'");
            return -1;
        }
    }

    if (*p == '0') {
        p++;
        // Leading zeroes
        if (p < end && IS_DIGIT(*p)) {
            PyErr_SetString(PyExc_ValueError, "Leading zeros are not allowed");
            return -1;
        }
    }
    else {
        // Inspired by: https://github.com/msgspec/msgspec/blob/main/src/msgspec/_core.c#L18716
        const size_t remaining = end - p;
        size_t n = Py_MIN(19, remaining);
        // 19 digits are definitely enough for u64
        // this allows us to skip overflow checks in the loop

        while (n) {
            c = *p;
            if (!IS_DIGIT(c)) {
                goto integer_not_0;
            }
            value = value * 10 + (uint64_t)(c - '0');
            n--;
            p++;
        }

        if (remaining > 19 && IS_DIGIT(*p))  {
            // fast path and overflow checking - TBD
            goto not_cinteger_no_error;
        }

integer_not_0:
        if (value == 0) {
            PyErr_SetString(PyExc_ValueError, "Invalid integer");
            return -1;
        }
    }


    c = *p;
    if (c == '.' || c == 'e' || c == 'E') {
        // floats and exponents
        goto not_cinteger_no_error;
    }

    if (!is_valid_number_keyword_delimiter(p, end)) {
        PyErr_SetString(PyExc_ValueError, "Invalid number delimiter");
        return -1;
    }


    int err = 1; // int64
    if (negative) {
        if (value > (1ULL << 63)) {
            goto not_cinteger_no_error;
        }

        if (value == (1ULL << 63)) {
            *i64 = INT64_MIN;
        }
        else {
            *i64 = -(int64_t)value;
        }
    }
    else {
        if (value > LLONG_MAX) {
            err = 2; // uint64
            *u64 = value;
        }
        else {
            *i64 = (int64_t)value;
        }
    }
    
    state->pos = p;
    return err;


not_cinteger_no_error:
    *new_pos = (char *)p;
    return 0;
}


#define STACK_BUFFER_LENGTH 128
static size_t int64_fast_path_hit = 0;
static size_t int64_fast_path_miss = 0;

static inline PyObject *
parse_int_or_float_value(DecoderState *state)
{
    assert(state);

    // fast int64/uint64 path
    char *new_pos;
    int64_t fast_signed_int_raw;
    uint64_t fast_usigned_int_raw;
    int err = parse_int64(state, &fast_signed_int_raw, &fast_usigned_int_raw, &new_pos);
    if (err == 1) {
        PyObject *ret = PyLong_FromLongLong(fast_signed_int_raw);

        if (ret == NULL) {
            return NULL;
        }
        int64_fast_path_hit++;

        return ret;
    }
    else if (err == 2) {
        PyObject *ret = PyLong_FromUnsignedLongLong(fast_usigned_int_raw);
        if (ret == NULL) {
            return NULL;
        }
        int64_fast_path_hit++;

        return ret;
    }
    else if (err == -1) {
        return NULL;
    }


    int64_fast_path_miss++;


    const char *inital_pos = state->pos;
    const char *p = new_pos;
    const char *end = state->end;
    bool is_float = false;

    // fallback to generic slow path
    if (*p >= '1' && *p <= '9') {
        while (p < end && IS_DIGIT(*p)) {
            p++;
        }
    }


    // Float
    if (*p == '.') {
        is_float = true;
        p++;

        if (p >= end || !IS_DIGIT(*p)) {
            goto invalid_number;
        }
        while (end - p >= 2) {
            if (!IS_DIGIT(p[0])) {
                break;
            }
            if (!IS_DIGIT(p[1])) {
                p += 1;
                break;
            }
            p += 2;
        }
        while (p < end) {
            if (!IS_DIGIT(*p)) {
                break;
            }
            p++;
        }
    }

    // Exponent
    if (p < end && (*p == 'e' || *p == 'E')) {
        is_float = true;
        p++;

        if (p < end && (*p == '+' || *p == '-')) {
            p++;
        }

        if (p >= end || !IS_DIGIT(*p)) {
            goto invalid_number;
        }
        p++;

        while (p < end && IS_DIGIT(*p)) {
            p++;
        }
    }

    const size_t length = p - inital_pos;

    PyObject *ret = NULL;
    char *conversion_end;
    if (is_float) {
        errno = 0;
        double value = strtod(inital_pos, &conversion_end);

        if (conversion_end != inital_pos + length || errno == ERANGE) {
            PyErr_SetString(PyExc_ValueError, "Invalid or out-of-range JSON number");
            return NULL;
        }

        ret = PyFloat_FromDouble(value);
    }
    else {
        char stack_buffer[STACK_BUFFER_LENGTH];
        char *buffer = stack_buffer;
        if (length > STACK_BUFFER_LENGTH) {
            buffer = PyMem_RawMalloc(length);
            if (buffer == NULL) {
                PyErr_SetString(PyExc_MemoryError, "Could not allocate buffer");
                return NULL;
            }
        }
        memcpy(buffer, inital_pos, length);
        buffer[length] = '\0';
        PyObject *temp = PyLong_FromString(buffer, &conversion_end, 10);

        if (temp == NULL) {
            if (length > STACK_BUFFER_LENGTH) {
                PyMem_RawFree(buffer);
            }
            goto invalid_number;
        }

        if (conversion_end != buffer + length) {
            Py_DECREF(temp);
            if (length > STACK_BUFFER_LENGTH) {
                PyMem_RawFree(buffer);
            }
            goto invalid_number;
        }


        if (length > STACK_BUFFER_LENGTH) {
            PyMem_RawFree(buffer);
        }

        ret = temp;
    }
    state->pos += length;
    return ret;

invalid_number:
    PyErr_SetString(PyExc_ValueError, "Invalid number reached");
    return NULL;
}

static inline PyObject *
parse_dict(DecoderState *state)
{
    state->pos++; // skip '{'
    PyObject *dict = PyDict_New();
    if (dict == NULL) {
        return NULL;
    }
    
    unsigned char c;

    PyObject *key = NULL;
    PyObject *value = NULL;
    bool first = true;

    // too lazy to split parsing the first key-value pair like what parse_list does
    while (1) {
        if (!skip_whitespaces(state, &c)) {
            goto error;
        }

        if (c == '}') {
            state->pos++;
            break;
        }
        else if (c == ',' && !first) {
            state->pos++;
            if (!skip_whitespaces(state, &c)) {
                goto error;
            }
        }
        else if (first) {
            first = false;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected a ',' or '}', got '%c' instead", c);
            goto error;
        }

        if (c == '"') {
            key = parse_string_key(state);
            if (key == NULL) {
                goto error;
            }
        }
        else if (c == '}') {
            PyErr_SetString(PyExc_ValueError, "Trailing commma");
            goto error;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected '\"' for a string key, got '%c' instead", c);
            goto error;
        }

        if (!skip_whitespaces(state, &c)) {
            goto error;
        }
        if (c != ':') {
            PyErr_Format(PyExc_ValueError, "Expected ':', got '%c' instead", c);
            goto error;
        }
        state->pos++; // skip ':'

        if (!skip_whitespaces(state, &c)) {
            goto error;
        }

        value = decode_json_value(state);
        if (value == NULL) {
            goto error;       
        }
        
        if (PyDict_SetItem(dict, key, value) < 0) {
            goto error;
        }

        Py_DECREF(key);
        key = NULL;

        Py_DECREF(value);
        value = NULL;
    }

    return dict;

error:
    Py_XDECREF(key);
    Py_XDECREF(value);
    Py_DECREF(dict);
    return NULL;
}


static size_t optimised_list_path = 0;
static size_t slow_list_path = 0;

// Inspired by: https://github.com/msgspec/msgspec/blob/main/src/msgspec/_core.c#L18293
#define LIST_CAPACITY(x) (((PyListObject *)x)->allocated)
#define ADD_VALUE_TO_LIST(array, c)                         \
 do {                                                       \
        PyObject *value = decode_json_value(state);         \
        if (value == NULL) {                                \
            goto error;                                     \
        }                                                   \
                                                            \
        if (LIST_CAPACITY((array)) > Py_SIZE((array))) {    \
            PyList_SET_ITEM(array, Py_SIZE((array)), value);\
            Py_SET_SIZE((array), Py_SIZE((array)) + 1);     \
            optimised_list_path++;                          \
        }                                                   \
        else {                                              \
            int status = PyList_Append((array), value);     \
            Py_DECREF(value);                               \
            slow_list_path++;                               \
            if (status < 0) goto error;                     \
        }                                                   \
                                                            \
        if (!skip_whitespaces(state, &(c))) {               \
            return NULL;                                    \
        }                                                   \
    } while (0)


static inline PyObject *
parse_list(DecoderState *state)
{
    assert(state);
    state->pos++; // skip '['
    PyObject *list = PyList_New(0);
    if (list == NULL) {
        return NULL;
    }

    unsigned char c;

    if (!skip_whitespaces(state, &c)) {
        return NULL;
    }

    if (c == ']') {
        state->pos++;
        return list;
    }
    else if (c == ',') {
        PyErr_SetString(PyExc_ValueError, "Trailing comma");
        goto error;
    }
    else {
        ADD_VALUE_TO_LIST(list, c); // already callls 'skip_whitespaces'
    }


    while (1) {
        if (c == ',') {
            state->pos++;
            if (!skip_whitespaces(state, &c)) {
                goto error;
            }
        }
        else if (c == ']') {
            state->pos++;
            break;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Expected a ',' or ']', got '%.100s' instead", state->pos);
            goto error;
        }

        if (c == '}') {
            PyErr_SetString(PyExc_ValueError, "Trailing comma");
            goto error;
        }

        ADD_VALUE_TO_LIST(list, c);
    }
    return list;

error:
    Py_DECREF(list);
    return NULL;
}


static inline PyObject *
json_search_path(DecoderState *state)
{
    const size_t size = state->path->size;
    bool err = false;
    for (size_t i = 0; i < state->path->size; i++) {
        const PathToken *token = &state->path->tokens[i];
        if (token->tp == JS_TOKEN_KEY) {
            if (i == size - 1) {
                // decode object
                PyObject *obj = dict_get_string(state, token, true, &err);
                return obj;
            }

            dict_get_string(state, token, false, &err);
            if (err == false) {
                return NULL;
            }
        }
        else {
            if (i == size - 1) {
                // decode object
                PyObject *obj = list_get_index(state, token->index, true, &err);
                return obj;
            }

            list_get_index(state, token->index, false, &err);
            if (err == false) {
                return NULL;
            }
        }
    }

    return NULL;
}

static inline PyObject *
decode_json_value(DecoderState *state)
{
    assert(state && state->pos < state->end);

    const char *end = state->end;
    const char *p = state->pos;

    int length = 0;
    PyObject *ret = NULL;

    switch (*p)
    {
        case '"':
            return parse_string_value(state);
        case '{':
            return parse_dict(state);
        case '[':
            return parse_list(state);
        
        case '-':
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
            return parse_int_or_float_value(state);


        /*
        Yes, I have tried doing (p[1] == 'r' || p[2] == 'u' ...)
        But it showed no performance gains

        And I have also tried incrementing p
        before comparing  
        Essentially: p++; memcmp(p, "rue", 3)
        */  
        case 't':
            length = 4;
            if (end - p < length || memcmp(p, "true", length))
                goto error;
            ret = Py_True;
            break;

        case 'f':
            length = 5;
            if (end - p < length || memcmp(p, "false", length))
                goto error;
            ret = Py_False;
            break;

        case 'n':
            length = 4;
            if (end - p < length || memcmp(p, "null", length))
                goto error;
            ret = Py_None;
            break;

        default:
            PyErr_Format(
                PyExc_ValueError,
                "Unexpected character '%c'",
                *p
            );
            return NULL;
    }

    // true - false - null
    state->pos += length;
    if (!is_valid_number_keyword_delimiter(state->pos, state->end)) {
        PyErr_Format(PyExc_ValueError, "Invalid keyword delimiter '%c'", *state->pos);
        return NULL;
    }

#if PY312_PLUS
    return ret;
#else
    // Singletons are not immortal in < 3.12
    return Py_NewRef(ret);
#endif


error:
    PyErr_Format(PyExc_ValueError, "Invalid character '%c'", *p);
    return NULL;
}


static inline PyObject *
ensure_no_trailing_data(DecoderState *state, PyObject *ret)
{
    while (state->pos < state->end) {
        const unsigned char curr_char = *state->pos;
        if (curr_char == ' ' || curr_char == '\n' || curr_char == '\t' || curr_char == '\r') {
            state->pos++;
        }
        else {
            Py_DECREF(ret);
            PyErr_SetString(PyExc_ValueError, "Trailing data");
            return NULL;
        }
    }

    return ret;
}




static inline bool
get_jsonpath_from_args(JsonPath *path, PyObject *const *args, const Py_ssize_t nattrs)
{
    assert(nattrs > 0 && path != NULL && args != NULL);

    PathToken *tokens = PyMem_RawMalloc(sizeof(PathToken) * nattrs);
    if (tokens == NULL) {
        PyErr_NoMemory();
        return false;
    }


    Py_ssize_t i;
    for (i = 0; i < nattrs; i++) {
        PyObject *arg = args[i + 1];
        PathToken *token = &tokens[i];
        if (PyUnicode_Check(arg)) {
            token->tp = JS_TOKEN_KEY;
            token->key.data = NULL; // initalise

            Py_ssize_t length;
            const char *data = PyUnicode_AsUTF8AndSize(arg, &length);
            if (data == NULL) {
                goto error;
            }

            char *buffer = PyMem_RawMalloc(length);
            if (buffer == NULL) {
                goto error;
            }
            memcpy(buffer, data, length);
            token->key.data = buffer;
            token->key.length = length;
        }
        else if (PyLong_Check(arg)){
            token->tp = JS_TOKEN_INDEX;
            const Py_ssize_t index = PyLong_AsSsize_t(arg);
            if (PyErr_Occurred()) {
                goto error;
            }
            token->index = index;
        }
        else {
            PyErr_Format(PyExc_ValueError, "Excpected an int (index) or str (key), got %.200s instead", Py_TYPE(arg)->tp_name);
            goto error;
        }
    }

    path->tokens = tokens;
    path->curr_index = 0;
    path->size = nattrs;
    return true;

error:
    for (Py_ssize_t j = 0; j < i; j++) {
        PathToken *token = &tokens[j];
        if (token->tp == JS_TOKEN_KEY && token->key.data != NULL) {
            PyMem_RawFree(token->key.data);
        }
    }
    PyMem_RawFree(tokens);

    if (!PyErr_Occurred()) {
        // avoid supressing ValueError
        PyErr_NoMemory();
    }
    return false;
}

static inline void
destroy_json_path(JsonPath *path)
{
    if (path == NULL) {
        return;
    }

    for (size_t i = 0; i < path->size; i++) {
        PathToken *token = &path->tokens[i];
        if (token == NULL) {
            continue;
        }
        if (token->tp == JS_TOKEN_KEY) {
            PyMem_RawFree(token->key.data);
        }
    }
    PyMem_RawFree(path->tokens);
}

static inline int
get_default_value(PyObject *const *args, const Py_ssize_t nargs, PyObject *kwnames, PyObject **default_value)
{
    Py_ssize_t nkwargs = kwnames ? PyTuple_GET_SIZE(kwnames) : 0;

    for (Py_ssize_t i = 0; i < nkwargs; i++) {
        PyObject *name = PyTuple_GET_ITEM(kwnames, i);
        PyObject *value = args[nargs + i];

        if (PyUnicode_CompareWithASCIIString(name, "default") == 0) {
            *default_value = value;
            return 1;
        }
        else {
            PyErr_SetString(PyExc_ValueError, "unexpected keyword argument");
            return -1;
        }
    }
    return 0;
}

static PyObject *
json_decode(PyObject *self, PyObject *const *args, Py_ssize_t nargs, PyObject *kwnames)
{
    if (nargs < 1) {
        PyErr_Format(PyExc_TypeError, "expected at least 1 argument, got %zd instead", nargs);
        return NULL;
    }

    PyObject *default_value = NULL;
    int status = get_default_value(args, nargs, kwnames, &default_value);
    if (status == -1) {
        // Error while parsing kwargs
        return NULL;
    }

    PyObject *to_decode = args[0];

    const char *data = NULL;
    Py_ssize_t length = 0;
    if (PyUnicode_Check(to_decode)) {
        data = PyUnicode_AsUTF8AndSize(to_decode, &length);
        if (data == NULL) {
            return NULL;
        }
    }
    else if (PyBytes_Check(to_decode)) {
        char *bytes;
        if (PyBytes_AsStringAndSize(to_decode, &bytes, &length) < 0) {
            return NULL;
        }
        data = bytes;
    }
    else {
        PyErr_Format(PyExc_TypeError, "Expected a str or bytes, got %.200s instead.", Py_TYPE(to_decode)->tp_name);
        return NULL;    
    }

    const char *end = data + length;
    DecoderState state = {.pos = data, .end = end, .path=NULL};
    JsonPath path;

    if (nargs > 1) {
        // -1 to exclude 'data'
        if (!get_jsonpath_from_args(&path, args, nargs - 1)) {
            return NULL;
        }
        state.path = &path;
    }

    unsigned char c;
    if (!skip_whitespaces(&state, &c)) {
        PyErr_SetString(PyExc_ValueError, "String does not contain any valid json objects");
        return NULL;
    }


    JsonStr *string_buffer = json_str_init();
    if (string_buffer == NULL) {
        return NULL;
    }
    state.string_buffer = string_buffer;


    PyObject *ret = NULL;
    if (state.path == NULL) {
        ret = decode_json_value(&state);
        json_str_destroy(string_buffer);
        if (ret == NULL) {
            return NULL;
        }
        return ensure_no_trailing_data(&state, ret);
    }

    ret = json_search_path(&state);

    // cleanup
    destroy_json_path(state.path);
    json_str_destroy(string_buffer);

    if (status == 1 && ret == NULL) {
        // a default value was provided and an error occurred
        PyObject *error = PyErr_Occurred();
        if (error != NULL && (PyErr_GivenExceptionMatches(error, PyExc_KeyError) || PyErr_GivenExceptionMatches(error, PyExc_IndexError))) {
            PyErr_Clear();
            return Py_NewRef(default_value);
        }
    }

    return ret;
}


static PyObject *
json_debug_stats(PyObject *self, PyObject *args)
{
    (void)args;
    printf("Key Cache - Hit: %zu, miss: %zu, collisions: %zu\n", keycache_hits, keycache_misses, keycache_collisions);
    printf("Int64 fast path - Hit: %zu, miss: %zu\n", int64_fast_path_hit, int64_fast_path_miss);
    printf("List Append fast path - Hit: %zu, miss: %zu\n", optimised_list_path, slow_list_path);
    
    printf("Key Cache: [");
    for (int i = 0; i < KEY_CACHE_SIZE; i++) {
        PyObject *key = dict_key_cache[i];
        if (key != NULL) {
            PyObject_Print(key, stdout, 0);
            printf(", ");
        }
    }
    printf("]");
    Py_RETURN_NONE;
}



static PyMethodDef methods[] = {
    {"json_decode", (PyCFunction)json_decode, METH_FASTCALL | METH_KEYWORDS, "Decode a json str object"},
    {"json_debug_stats", (PyCFunction)json_debug_stats, METH_VARARGS, "Debug stats"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT,
    "specific_json",
    NULL,
    -1,
    methods
};

PyMODINIT_FUNC PyInit__core(void)
{
    return PyModule_Create(&module);
}