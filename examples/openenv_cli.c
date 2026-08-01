#define _POSIX_C_SOURCE 200809L

/* openenv_cli.c — a terminal made for exploring any OpenEnv environment.
 *
 * The server supplies every piece of environment knowledge this program uses:
 * GET /metadata names the experience, GET /schema describes its actions, and
 * observation.input_text (when present) is its human-facing view. A one-field
 * action gets a one-value prompt. A multi-field action gets a guided form. Any
 * action can always be entered as exact JSON. Integer descriptions such as
 * "0 up, 1 right" become arrow-key controls without naming the environment.
 *
 * The quiet interface is for interaction. -v adds decoded OpenEnv messages; -vv adds
 * short explanations of why each message has that shape. For raw HTTP and
 * WebSocket bytes, openenv-probe remains the deliberately lower-level tool.
 */

#include <openenv/embed.h>
#include <openenv/openenv.h>

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

#define CLI_KEEP_MAX    ((size_t) 4194304)
#define CLI_SCRATCH_MAX ((size_t) 1048576)
#define CLI_PRINT_MAX   ((size_t) 4194304)
#define CLI_LINE_MAX    ((size_t) 65536)
#define CLI_ACTION_MAX  256
#define CLI_PUMP_MS     15000

#define EXIT_OK    0
#define EXIT_FAIL  1
#define EXIT_USAGE 2

typedef enum { MODE_CONNECT = 0, MODE_DESCRIBE, MODE_EXEC, MODE_DOCTOR } cli_mode;
typedef enum { VIEW_AUTO = 0, VIEW_TEXT, VIEW_JSON, VIEW_BOTH } view_mode;
typedef enum { INPUT_AUTO = 0, INPUT_LINE, INPUT_KEYS } input_mode;

typedef struct {
    cli_mode    mode;
    view_mode   view;
    input_mode  input;
    const char *url;
    const char *reset_json;
    const char *actions[CLI_ACTION_MAX];
    int         action_count;
    int         repeat;
    int         max_steps;
    int         wait_ms;
    int         call_ms;
    bool        trace;
    bool        teach;
    bool        scroll;
    bool        color;
    bool        exact_json;
    bool        self_test;
} config;

typedef struct {
    const oe_json *schema;
    const oe_json *properties;
    const oe_json *single_schema;
    const char    *single_name;
    const char    *single_type;
    size_t         count;
} action_shape;

typedef struct {
    struct termios saved;
    bool           active;
} terminal;

typedef struct {
    config         cfg;
    oe_client     *client;
    oe_arena      *keep;
    oe_arena      *scratch;
    oe_arena      *printing;
    const oe_json *metadata;
    const oe_json *schema_doc;
    action_shape   action;
    terminal       term;
    int            step;
    double         total;
    bool           done;
    bool           taught_http;
    bool           taught_reset;
    bool           taught_result;
    bool           taught_state;
} app;

typedef enum {
    COMMAND_NONE = 0,
    COMMAND_QUIT,
    COMMAND_RESET,
    COMMAND_FORM,
    COMMAND_ACTION
} command_kind;

typedef struct {
    command_kind kind;
    const char  *argument;
} command;

static volatile sig_atomic_t interrupted = 0;

static bool ascii_digit(unsigned char c)
{
    return c >= (unsigned char) '0' && c <= (unsigned char) '9';
}

static bool ascii_alpha(unsigned char c)
{
    return (c >= (unsigned char) 'a' && c <= (unsigned char) 'z') ||
           (c >= (unsigned char) 'A' && c <= (unsigned char) 'Z');
}

static unsigned char ascii_lower(unsigned char c)
{
    if (c >= (unsigned char) 'A' && c <= (unsigned char) 'Z') {
        return (unsigned char) (c + ((unsigned char) 'a' - (unsigned char) 'A'));
    }
    return c;
}

static void on_signal(int signum)
{
    (void) signum;
    interrupted = 1;
}

static void usage(FILE *out)
{
    fprintf(out,
            "openenv — connect to, describe, and diagnose any OpenEnv environment\n\n"
            "usage:\n"
            "  openenv [connect] [URL] [options]\n"
            "  openenv describe [URL] [--json] [-v|-vv]\n"
            "  openenv exec [URL] --step JSON [--step JSON ...] [options]\n"
            "  openenv doctor [URL] [-v|-vv]\n\n"
            "URL defaults to http://127.0.0.1:8000. Examples:\n"
            "  openenv http://127.0.0.1:8767       open an interactive session\n"
            "  openenv connect :8767 -vv           same, with protocol teaching\n"
            "  openenv describe :8767              metadata and action reference\n"
            "  openenv exec :8767 -s '1' -s '2' -v reset, then take two steps\n"
            "  openenv doctor :8767                check the complete client path\n\n"
            "options:\n"
            "  -v, --trace          show decoded logical protocol messages\n"
            "  -vv, --teach         trace and explain the protocol as it happens\n"
            "  -s, --step VALUE     step data or single-field shorthand (exec)\n"
            "  --reset JSON         reset data object; for example '{\"seed\":7}'\n"
            "  --repeat N           repeat the exec step list N times (default 1)\n"
            "  --max-steps N        stop exec after N steps (default 1000)\n"
            "  --view MODE          auto, text, json, or both (connect)\n"
            "  --keys / --line      choose direct keys or a line prompt\n"
            "  --scroll             keep history instead of redrawing the screen\n"
            "  --no-color           disable color (NO_COLOR works too)\n"
            "  --wait-ms N          wait this long for /health (default 5000)\n"
            "  --call-ms N          per-call timeout (default 60000)\n"
            "  --json               one machine-readable document (describe)\n"
            "  --help, --version\n\n"
            "Inside connect, type :help. Exact JSON is always available; shortcuts\n"
            "are conveniences inferred from /schema, never environment knowledge.\n"
            "This C99 client speaks plaintext HTTP/WS. Put a local TLS proxy in\n"
            "front of HTTPS/WSS environments.\n");
}

static void color(const app *a, const char *code)
{
    if (a->cfg.color) {
        fputs(code, stdout);
    }
}

static void peer_bytes(FILE *out, const char *p, size_t n, bool keep_newlines)
{
    size_t i;

    if (p == NULL) {
        return;
    }
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];

        if ((c == '\n' && keep_newlines) || c == '\t') {
            fputc((int) c, out);
        } else if (c < 0x20u || c == 0x7fu) {
            fprintf(out, "\\x%02x", (unsigned int) c);
        } else {
            fputc((int) c, out);
        }
    }
}

static void peer_cstr(FILE *out, const char *s, bool keep_newlines)
{
    if (s != NULL) {
        peer_bytes(out, s, strlen(s), keep_newlines);
    }
}

static void json_string(FILE *out, const char *p, size_t n)
{
    size_t i;

    fputc('"', out);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];

        switch (c) {
        case '"':
            fputs("\\\"", out);
            break;
        case '\\':
            fputs("\\\\", out);
            break;
        case '\b':
            fputs("\\b", out);
            break;
        case '\f':
            fputs("\\f", out);
            break;
        case '\n':
            fputs("\\n", out);
            break;
        case '\r':
            fputs("\\r", out);
            break;
        case '\t':
            fputs("\\t", out);
            break;
        default:
            if (c < 0x20u || c == 0x7fu) {
                fprintf(out, "\\u%04x", (unsigned int) c);
            } else {
                fputc((int) c, out);
            }
            break;
        }
    }
    fputc('"', out);
}

static void encoded_json_bytes(FILE *out, const char *p, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];

        /* The JSON writer has already escaped C0 bytes. DEL is legal raw JSON,
         * but spelling it as a JSON escape keeps a decoded trace both safe for
         * terminals and valid for somebody who copies it into a parser. */
        if (c == 0x7fu) {
            fputs("\\u007f", out);
        } else {
            fputc((int) c, out);
        }
    }
}

static bool print_compact(app *a, const oe_json *v)
{
    oe_buf     *b;
    const char *p = NULL;
    size_t      n = 0;

    oe_arena_reset(a->printing);
    b = oe_buf_new(a->printing);
    if (b == NULL || oe_json_write(v, b) != OE_OK || !oe_buf_ok(b)) {
        fputs("<value too large to print>", stdout);
        return false;
    }
    oe_buf_bytes(b, &p, &n);
    encoded_json_bytes(stdout, p, n);
    return true;
}

static bool print_compact_exact(app *a, const oe_json *v)
{
    oe_buf     *b;
    const char *p = NULL;
    size_t      n = 0;

    oe_arena_reset(a->printing);
    b = oe_buf_new(a->printing);
    if (b == NULL || oe_json_write(v, b) != OE_OK || !oe_buf_ok(b)) {
        return false;
    }
    oe_buf_bytes(b, &p, &n);
    return fwrite(p, 1, n, stdout) == n;
}

static void indent(int depth)
{
    int i;

    for (i = 0; i < depth; i++) {
        fputs("  ", stdout);
    }
}

static void print_pretty(const oe_json *v, int depth)
{
    size_t i;

    if (v == NULL) {
        fputs("null", stdout);
        return;
    }
    switch (oe_kind_of(v)) {
    case OE_NULL:
        fputs("null", stdout);
        break;
    case OE_BOOL:
        fputs(oe_as_bool(v, false) ? "true" : "false", stdout);
        break;
    case OE_INT:
        fprintf(stdout, "%lld", (long long) oe_as_int(v, 0));
        break;
    case OE_REAL:
        fprintf(stdout, "%.17g", oe_as_real(v, 0.0));
        break;
    case OE_STR: {
        const char *p = NULL;
        size_t      n = 0;

        (void) oe_as_slice(v, &p, &n);
        json_string(stdout, p, n);
        break;
    }
    case OE_ARR:
        if (oe_len(v) == 0) {
            fputs("[]", stdout);
            break;
        }
        fputs("[\n", stdout);
        for (i = 0; i < oe_len(v); i++) {
            indent(depth + 1);
            print_pretty(oe_at(v, i), depth + 1);
            fputs((i + 1 < oe_len(v)) ? ",\n" : "\n", stdout);
        }
        indent(depth);
        fputc(']', stdout);
        break;
    case OE_OBJ:
        if (oe_len(v) == 0) {
            fputs("{}", stdout);
            break;
        }
        fputs("{\n", stdout);
        for (i = 0; i < oe_len(v); i++) {
            const char *key = oe_key_at(v, i);

            indent(depth + 1);
            json_string(stdout, key, strlen(key));
            fputs(": ", stdout);
            print_pretty(oe_val_at(v, i), depth + 1);
            fputs((i + 1 < oe_len(v)) ? ",\n" : "\n", stdout);
        }
        indent(depth);
        fputc('}', stdout);
        break;
    }
}

static const char *schema_type(const oe_json *schema)
{
    const char    *type = oe_obj_get_str(schema, "type", NULL);
    const oe_json *any;
    size_t         i;

    if (type != NULL) {
        return type;
    }
    any = oe_obj_get(schema, "anyOf");
    for (i = 0; i < oe_len(any); i++) {
        type = oe_obj_get_str(oe_at(any, i), "type", NULL);
        if (type != NULL && strcmp(type, "null") != 0) {
            return type;
        }
    }
    return "value";
}

static bool is_metadata_property(const char *name)
{
    return name != NULL && strcmp(name, "metadata") == 0;
}

static action_shape describe_action(const oe_json *schema_doc)
{
    action_shape shape;
    size_t       i;

    memset(&shape, 0, sizeof shape);
    shape.schema     = oe_obj_get(schema_doc, "action");
    shape.properties = oe_obj_get(shape.schema, "properties");
    for (i = 0; i < oe_len(shape.properties); i++) {
        const char *name = oe_key_at(shape.properties, i);

        if (is_metadata_property(name)) {
            continue;
        }
        shape.count++;
        if (shape.count == 1) {
            shape.single_name   = name;
            shape.single_schema = oe_val_at(shape.properties, i);
            shape.single_type   = schema_type(shape.single_schema);
        }
    }
    if (shape.count != 1) {
        shape.single_name   = NULL;
        shape.single_schema = NULL;
        shape.single_type   = NULL;
    }
    return shape;
}

static bool required_property(const oe_json *schema, const char *name)
{
    const oe_json *required = oe_obj_get(schema, "required");
    size_t         i;

    for (i = 0; i < oe_len(required); i++) {
        const char *item = oe_as_str(oe_at(required, i), NULL);

        if (item != NULL && strcmp(item, name) == 0) {
            return true;
        }
    }
    return false;
}

static void print_enum(const oe_json *schema)
{
    const oe_json *values = oe_obj_get(schema, "enum");
    size_t         i;

    if (oe_kind_of(values) != OE_ARR || oe_len(values) == 0) {
        return;
    }
    fputs("      choices: ", stdout);
    for (i = 0; i < oe_len(values); i++) {
        if (i > 0) {
            fputs(", ", stdout);
        }
        fprintf(stdout, "#%lu=", (unsigned long) (i + 1));
        print_pretty(oe_at(values, i), 0);
    }
    fputc('\n', stdout);
}

static void print_action_reference(const app *a)
{
    const oe_json *props = a->action.properties;
    size_t         i;

    color(a, "\033[1m");
    puts("Action reference");
    color(a, "\033[0m");
    if (a->action.count == 0) {
        puts("  {}  (this environment declares no action fields)");
        return;
    }
    for (i = 0; i < oe_len(props); i++) {
        const char    *name = oe_key_at(props, i);
        const oe_json *prop = oe_val_at(props, i);
        const char    *desc;
        const oe_json *dflt;

        if (is_metadata_property(name)) {
            continue;
        }
        printf("  ");
        peer_cstr(stdout, name, false);
        fputs("  <", stdout);
        peer_cstr(stdout, schema_type(prop), false);
        fputc('>', stdout);
        if (required_property(a->action.schema, name)) {
            fputs("  required", stdout);
        }
        dflt = oe_obj_get(prop, "default");
        if (dflt != NULL) {
            fputs("  default=", stdout);
            print_pretty(dflt, 0);
        }
        fputc('\n', stdout);
        desc = oe_obj_get_str(prop, "description", NULL);
        if (desc != NULL) {
            fputs("      ", stdout);
            peer_cstr(stdout, desc, true);
            fputc('\n', stdout);
        }
        print_enum(prop);
    }
}

static bool json_value_matches(const oe_json *v, const char *type)
{
    oe_kind kind = oe_kind_of(v);

    if (strcmp(type, "value") == 0) {
        return true;
    }
    if (strcmp(type, "string") == 0) {
        return kind == OE_STR;
    }
    if (strcmp(type, "integer") == 0) {
        return kind == OE_INT;
    }
    if (strcmp(type, "number") == 0) {
        return kind == OE_INT || kind == OE_REAL;
    }
    if (strcmp(type, "boolean") == 0) {
        return kind == OE_BOOL;
    }
    if (strcmp(type, "object") == 0) {
        return kind == OE_OBJ;
    }
    if (strcmp(type, "array") == 0) {
        return kind == OE_ARR;
    }
    if (strcmp(type, "null") == 0) {
        return kind == OE_NULL;
    }
    return true;
}

static const oe_json *enum_choice(const oe_json *schema, const char *line)
{
    const oe_json *values = oe_obj_get(schema, "enum");
    char          *end    = NULL;
    long           choice;

    if (line[0] != '#' || oe_kind_of(values) != OE_ARR) {
        return NULL;
    }
    errno  = 0;
    choice = strtol(line + 1, &end, 10);
    if (errno != 0 || end == line + 1 || *end != '\0' || choice < 1 ||
        (unsigned long) choice > (unsigned long) oe_len(values)) {
        return NULL;
    }
    return oe_at(values, (size_t) (choice - 1));
}

static const oe_json *parse_property_value(oe_arena *arena, const oe_json *schema,
                                           const char *line, char *why, size_t why_cap)
{
    const char    *type = schema_type(schema);
    const oe_json *v;
    const oe_json *choice;
    oe_json       *holder;
    oe_err         e = OE_OK;

    choice = enum_choice(schema, line);
    if (choice != NULL) {
        return choice;
    }
    holder = oe_json_obj(arena);
    if (strcmp(type, "string") == 0 && line[0] != '"') {
        oe_obj_set_str(holder, "value", line);
        return oe_obj_get(holder, "value");
    }
    if (strcmp(type, "boolean") == 0) {
        if (strcmp(line, "y") == 0 || strcmp(line, "yes") == 0 || strcmp(line, "1") == 0) {
            oe_obj_set_bool(holder, "value", true);
            return oe_obj_get(holder, "value");
        }
        if (strcmp(line, "n") == 0 || strcmp(line, "no") == 0 || strcmp(line, "0") == 0) {
            oe_obj_set_bool(holder, "value", false);
            return oe_obj_get(holder, "value");
        }
    }
    v = oe_json_parse(arena, line, strlen(line), &e);
    if (e != OE_OK || v == NULL) {
        (void) snprintf(why, why_cap, "expected %s or an enum choice such as #1", type);
        return NULL;
    }
    if (!json_value_matches(v, type)) {
        (void) snprintf(why, why_cap, "expected %s, received a different JSON type", type);
        return NULL;
    }
    return v;
}

static oe_json *parse_action_value(app *a, const char *line, char *why, size_t why_cap)
{
    oe_json       *action;
    const oe_json *value;
    const char    *first;
    oe_err         e = OE_OK;

    if (line == NULL) {
        (void) snprintf(why, why_cap, "no action was provided");
        return NULL;
    }
    first = line;
    while (*first == ' ' || *first == '\t' || *first == '\r' || *first == '\n') {
        first++;
    }
    if (*first == '{') {
        action = oe_json_parse(a->scratch, line, strlen(line), &e);
        if (e != OE_OK || oe_kind_of(action) != OE_OBJ) {
            (void) snprintf(why, why_cap, "an exact action must be one JSON object");
            return NULL;
        }
        return action;
    }
    if (a->action.count != 1) {
        (void) snprintf(why, why_cap,
                        "this action has %lu fields; enter a JSON object or use :form",
                        (unsigned long) a->action.count);
        return NULL;
    }
    action = oe_json_obj(a->scratch);
    value  = parse_property_value(a->scratch, a->action.single_schema, line, why, why_cap);
    if (value == NULL) {
        return NULL;
    }
    oe_obj_set_json(action, a->action.single_name, value);
    if (!oe_arena_ok(a->scratch)) {
        (void) snprintf(why, why_cap, "the action exceeded the CLI's 1 MiB work budget");
        return NULL;
    }
    return action;
}

static bool token_equal(const char *a, size_t n, const char *word)
{
    size_t i;

    if (strlen(word) != n) {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (ascii_lower((unsigned char) a[i]) != ascii_lower((unsigned char) word[i])) {
            return false;
        }
    }
    return true;
}

/* Read patterns such as "0 up, 1 right" from the schema's prose. The parser is
 * deliberately modest: prose is a hint for controls, never a validation rule.
 * A missed hint merely leaves the exact numeric and JSON inputs available. */
static bool described_integer(const char *description, const char *word, int64_t *out)
{
    const char *p = description;

    if (description == NULL) {
        return false;
    }
    while (*p != '\0') {
        char      *end = NULL;
        long long  number;
        const char *start;

        if (!ascii_digit((unsigned char) *p) &&
            !((*p == '-' || *p == '+') && ascii_digit((unsigned char) p[1]))) {
            p++;
            continue;
        }
        errno  = 0;
        number = strtoll(p, &end, 10);
        if (errno != 0 || end == p) {
            p = end != p ? end : p + 1;
            continue;
        }
        p = end;
        while (*p != '\0' && !ascii_alpha((unsigned char) *p)) {
            p++;
        }
        start = p;
        while (ascii_alpha((unsigned char) *p)) {
            p++;
        }
        if (token_equal(start, (size_t) (p - start), word)) {
            *out = (int64_t) number;
            return true;
        }
    }
    return false;
}

static bool key_integer(const action_shape *shape, int key, int64_t *out)
{
    const char *desc;
    const char *word = NULL;
    char        digit[2];

    if (shape->count != 1 || shape->single_type == NULL ||
        strcmp(shape->single_type, "integer") != 0) {
        return false;
    }
    desc = oe_obj_get_str(shape->single_schema, "description", NULL);
    switch (key) {
    case 'a':
    case 'h':
    case 1000:
        word = "left";
        break;
    case 'd':
    case 'l':
    case 1001:
        word = "right";
        break;
    case 'w':
    case 'k':
    case 1002:
        if (described_integer(desc, "up", out)) {
            return true;
        }
        word = "straight";
        break;
    case 's':
    case 'j':
    case 1003:
        if (described_integer(desc, "down", out)) {
            return true;
        }
        word = "stay";
        break;
    case ' ':
        if (described_integer(desc, "straight", out)) {
            return true;
        }
        word = "stay";
        break;
    default:
        break;
    }
    if (word != NULL && described_integer(desc, word, out)) {
        return true;
    }
    if (key >= '0' && key <= '9') {
        digit[0] = (char) key;
        digit[1] = '\0';
        *out     = (int64_t) strtol(digit, NULL, 10);
        return true;
    }
    return false;
}

static void reward_json(oe_reward reward)
{
    switch (reward.tag) {
    case OE_R_NULL:
        fputs("null", stdout);
        break;
    case OE_R_BOOL:
        fputs(reward.as.b ? "true" : "false", stdout);
        break;
    case OE_R_INT:
        fprintf(stdout, "%lld", (long long) reward.as.i);
        break;
    case OE_R_REAL:
        fprintf(stdout, "%.17g", reward.as.d);
        break;
    }
}

static double reward_number(oe_reward reward)
{
    switch (reward.tag) {
    case OE_R_NULL:
        return 0.0;
    case OE_R_BOOL:
        return reward.as.b ? 1.0 : 0.0;
    case OE_R_INT:
        return (double) reward.as.i;
    case OE_R_REAL:
        return reward.as.d;
    }
    return 0.0;
}

static void trace_http(app *a, const char *path, const oe_json *reply)
{
    if (!a->cfg.trace) {
        return;
    }
    color(a, "\033[36m");
    printf("\n  -> HTTP GET %s\n  <- HTTP 200 ", path);
    color(a, "\033[0m");
    (void) print_compact(a, reply);
    fputc('\n', stdout);
    if (a->cfg.teach && !a->taught_http) {
        a->taught_http = true;
        color(a, "\033[2m");
        puts("     HTTP discovery is stateless. /metadata is for people; /schema is the");
        puts("     machine-readable contract used to build the controls below.");
        color(a, "\033[0m");
    }
}

static void trace_send(app *a, const char *type, const oe_json *data)
{
    if (!a->cfg.trace) {
        return;
    }
    color(a, "\033[36m");
    fputs("\n  -> WS  {\"type\":", stdout);
    json_string(stdout, type, strlen(type));
    if (data != NULL) {
        fputs(",\"data\":", stdout);
        (void) print_compact(a, data);
    }
    fputs("}\n", stdout);
    color(a, "\033[0m");
    if (a->cfg.teach && strcmp(type, "reset") == 0 && !a->taught_reset) {
        a->taught_reset = true;
        color(a, "\033[2m");
        puts("     OpenEnv is lock-step: there are no request IDs. The next data frame is");
        puts("     the answer to this one. Reset data is optional and environment-defined.");
        color(a, "\033[0m");
    }
}

static void trace_result(app *a, const oe_result *result)
{
    if (!a->cfg.trace) {
        return;
    }
    color(a, "\033[36m");
    if (result->error != OE_WSERR_NONE) {
        fputs("  <- WS  {\"type\":\"error\",\"data\":{\"message\":", stdout);
        json_string(stdout, result->message != NULL ? result->message : "",
                    result->message != NULL ? strlen(result->message) : 0);
        fputs(",\"code\":", stdout);
        json_string(stdout, oe_wserr_name(result->error),
                    strlen(oe_wserr_name(result->error)));
        fputs("}}\n", stdout);
        color(a, "\033[0m");
        return;
    }
    fputs("  <- WS  {\"type\":\"observation\",\"data\":{\"observation\":", stdout);
    (void) print_compact(a, result->observation);
    fputs(",\"reward\":", stdout);
    reward_json(result->reward);
    fputs(",\"done\":", stdout);
    fputs(result->done ? "true" : "false", stdout);
    if (result->metadata != NULL) {
        fputs(",\"metadata\":", stdout);
        (void) print_compact(a, result->metadata);
    }
    fputs("}}\n", stdout);
    color(a, "\033[0m");
    if (a->cfg.teach && !a->taught_result) {
        a->taught_result = true;
        color(a, "\033[2m");
        puts("     reward and done are beside observation, not inside it. done is the only");
        puts("     terminal signal: OpenEnv has no terminated/truncated pair or info dict.");
        color(a, "\033[0m");
    }
}

static bool report_result_error(const app *a, const oe_result *result)
{
    (void) a;
    if (result->error == OE_WSERR_NONE) {
        return false;
    }
    fprintf(stderr, "server returned %s", oe_wserr_name(result->error));
    if (result->message != NULL) {
        fputs(": ", stderr);
        peer_cstr(stderr, result->message, true);
    }
    fputc('\n', stderr);
    if (oe_wserr_terminal(result->error)) {
        fputs("That code is terminal, so this session cannot continue.\n", stderr);
    }
    return true;
}

static void report_call_error(const char *operation, oe_err e, const oe_client *client)
{
    fprintf(stderr, "openenv: %s failed: %s", operation, oe_err_name(e));
    if (client != NULL && oe_client_error(client)[0] != '\0') {
        fputs(" (", stderr);
        peer_cstr(stderr, oe_client_error(client), true);
        fputc(')', stderr);
    }
    fputc('\n', stderr);
}

static void print_reward_status(oe_reward reward)
{
    reward_json(reward);
    switch (reward.tag) {
    case OE_R_NULL:
        break;
    case OE_R_BOOL:
        fputs(" bool", stdout);
        break;
    case OE_R_INT:
        fputs(" int", stdout);
        break;
    case OE_R_REAL:
        fputs(" real", stdout);
        break;
    }
}

static void render_observation(app *a, const oe_result *result)
{
    const oe_json *text_value = oe_obj_get(result->observation, "input_text");
    const char    *text       = NULL;
    size_t         text_len   = 0;
    bool           has_text   = oe_as_slice(text_value, &text, &text_len) && text_len > 0;
    bool           show_text  = a->cfg.view == VIEW_TEXT || a->cfg.view == VIEW_BOTH ||
                       (a->cfg.view == VIEW_AUTO && has_text);
    bool show_json = a->cfg.view == VIEW_JSON || a->cfg.view == VIEW_BOTH ||
                     (a->cfg.view == VIEW_AUTO && !has_text);

    if (!a->cfg.scroll && isatty(STDOUT_FILENO) && !a->cfg.trace) {
        fputs("\033[H\033[2J", stdout);
    } else {
        fputc('\n', stdout);
    }
    if (show_text && has_text) {
        peer_bytes(stdout, text, text_len, true);
        if (text[text_len - 1] != '\n') {
            fputc('\n', stdout);
        }
    } else if (show_text) {
        color(a, "\033[2m");
        puts("(observation has no input_text; showing JSON)");
        color(a, "\033[0m");
        show_json = true;
    }
    if (show_json) {
        if (show_text && has_text) {
            color(a, "\033[2m");
            puts("--- complete observation ---");
            color(a, "\033[0m");
        }
        print_pretty(result->observation, 0);
        fputc('\n', stdout);
    }
    color(a, "\033[1m");
    printf("step %d", a->step);
    color(a, "\033[0m");
    fputs("  reward ", stdout);
    print_reward_status(result->reward);
    printf("  return %.6g  %s\n", a->total, result->done ? "done" : "running");
}

static bool terminal_enable(terminal *term)
{
    struct termios raw;

    if (term->active) {
        return true;
    }
    if (!isatty(STDIN_FILENO)) {
        return false;
    }
    if (tcgetattr(STDIN_FILENO, &term->saved) != 0) {
        return false;
    }
    raw = term->saved;
    raw.c_lflag &= (tcflag_t) ~(ICANON | ECHO);
    raw.c_cc[VMIN]  = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return false;
    }
    term->active = true;
    return true;
}

static void terminal_disable(terminal *term)
{
    if (term->active) {
        (void) tcsetattr(STDIN_FILENO, TCSANOW, &term->saved);
        term->active = false;
    }
}

static int wait_stdin(app *a)
{
    for (;;) {
        fd_set         readers;
        struct timeval timeout;
        int            ready;

        if (interrupted) {
            return -1;
        }
        FD_ZERO(&readers);
        FD_SET(STDIN_FILENO, &readers);
        timeout.tv_sec  = CLI_PUMP_MS / 1000;
        timeout.tv_usec = (CLI_PUMP_MS % 1000) * 1000;
        ready = select(STDIN_FILENO + 1, &readers, NULL, NULL, &timeout);
        if (ready > 0) {
            return 1;
        }
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (a->client != NULL) {
            oe_err e = oe_client_pump(a->client, 0);

            if (e != OE_OK) {
                report_call_error("idle heartbeat", e, a->client);
                return -1;
            }
        }
    }
}

static int read_line(app *a, const char *prompt, char *line, size_t cap)
{
    size_t n;

    terminal_disable(&a->term);
    fputs(prompt, stdout);
    fflush(stdout);
    if (wait_stdin(a) <= 0 || fgets(line, (int) cap, stdin) == NULL) {
        return 0;
    }
    n = strlen(line);
    if (n > 0 && line[n - 1] == '\n') {
        line[--n] = '\0';
        if (n > 0 && line[n - 1] == '\r') {
            line[n - 1] = '\0';
        }
        return 1;
    }
    if (!feof(stdin)) {
        int c;

        do {
            c = fgetc(stdin);
        } while (c != '\n' && c != EOF);
        fprintf(stderr, "openenv: input is longer than %lu bytes; it was not sent\n",
                (unsigned long) (cap - 1));
        line[0] = '\0';
        return 2;
    }
    return 1;
}

static int read_key(app *a)
{
    unsigned char c;

    if (wait_stdin(a) <= 0 || read(STDIN_FILENO, &c, 1) != 1) {
        return -1;
    }
    if (c == 0x1bu) {
        fd_set         readers;
        struct timeval short_wait;
        unsigned char  second;
        unsigned char  third;

        FD_ZERO(&readers);
        FD_SET(STDIN_FILENO, &readers);
        short_wait.tv_sec  = 0;
        short_wait.tv_usec = 50000;
        if (select(STDIN_FILENO + 1, &readers, NULL, NULL, &short_wait) <= 0 ||
            read(STDIN_FILENO, &second, 1) != 1 || second != '[' ||
            read(STDIN_FILENO, &third, 1) != 1) {
            return (int) c;
        }
        switch (third) {
        case 'D':
            return 1000;
        case 'C':
            return 1001;
        case 'A':
            return 1002;
        case 'B':
            return 1003;
        default:
            return (int) c;
        }
    }
    return (int) c;
}

static void key_help(const app *a)
{
    const char *desc = oe_obj_get_str(a->action.single_schema, "description", NULL);
    int64_t     value;
    bool        any = false;

    color(a, "\033[2m");
    fputs("keys: ", stdout);
    if (described_integer(desc, "left", &value)) {
        printf("left/a=%lld  ", (long long) value);
        any = true;
    }
    if (described_integer(desc, "right", &value)) {
        printf("right/d=%lld  ", (long long) value);
        any = true;
    }
    if (described_integer(desc, "up", &value)) {
        printf("up/w=%lld  ", (long long) value);
        any = true;
    } else if (described_integer(desc, "straight", &value)) {
        printf("up/w/space=straight(%lld)  ", (long long) value);
        any = true;
    }
    if (described_integer(desc, "down", &value)) {
        printf("down/s=%lld  ", (long long) value);
        any = true;
    } else if (described_integer(desc, "stay", &value)) {
        printf("down/s/space=stay(%lld)  ", (long long) value);
        any = true;
    }
    if (!any) {
        fputs("0-9=action  ", stdout);
    } else {
        fputs("0-9=exact  ", stdout);
    }
    fputs("enter=type  r=reset  t=trace  ?=help  q=quit\n", stdout);
    color(a, "\033[0m");
}

static bool action_form(app *a, oe_json **out)
{
    oe_json       *action = oe_json_obj(a->scratch);
    size_t         i;
    char           line[CLI_LINE_MAX];
    char           why[160];

    puts("\nGuided action form — blank keeps a default or omits an optional field.");
    puts("Type :cancel at any prompt. Complex fields accept JSON.");
    for (i = 0; i < oe_len(a->action.properties); i++) {
        const char    *name = oe_key_at(a->action.properties, i);
        const oe_json *prop = oe_val_at(a->action.properties, i);
        const oe_json *dflt;
        const char    *desc;
        bool           required;

        if (is_metadata_property(name)) {
            continue;
        }
        required = required_property(a->action.schema, name);
        dflt     = oe_obj_get(prop, "default");
        printf("\n  ");
        peer_cstr(stdout, name, false);
        fputs(" <", stdout);
        peer_cstr(stdout, schema_type(prop), false);
        fputc('>', stdout);
        if (required) {
            fputs(" required", stdout);
        }
        fputc('\n', stdout);
        desc = oe_obj_get_str(prop, "description", NULL);
        if (desc != NULL) {
            fputs("    ", stdout);
            peer_cstr(stdout, desc, true);
            fputc('\n', stdout);
        }
        print_enum(prop);
        if (dflt != NULL) {
            fputs("    default: ", stdout);
            print_pretty(dflt, 0);
            fputc('\n', stdout);
        }
        for (;;) {
            const oe_json *value;
            int            read_status = read_line(a, "    value> ", line, sizeof line);

            if (read_status == 0) {
                return false;
            }
            if (read_status == 2) {
                continue;
            }
            if (strcmp(line, ":cancel") == 0) {
                puts("Form cancelled.");
                return false;
            }
            if (line[0] == '\0' && !required) {
                break;
            }
            if (line[0] == '\0' && dflt != NULL) {
                break;
            }
            if (line[0] == '\0') {
                puts("    This field is required.");
                continue;
            }
            value = parse_property_value(a->scratch, prop, line, why, sizeof why);
            if (value == NULL) {
                fputs("    ", stdout);
                peer_cstr(stdout, why, true);
                fputs(".\n", stdout);
                continue;
            }
            oe_obj_set_json(action, name, value);
            break;
        }
    }
    *out = action;
    return oe_arena_ok(a->scratch);
}

static void session_help(const app *a)
{
    puts("\nSession commands");
    puts("  :help                 this page");
    puts("  :form                 guided fields generated from /schema");
    puts("  :json { ... }         send one exact action object");
    puts("  :value VALUE          single-field shorthand, even when VALUE starts ':'");
    puts("  :reset [JSON]         start a new episode; optional reset data object");
    puts("  :state                request the full WebSocket state dump");
    puts("  :schema / :metadata   revisit what the server published");
    puts("  :view auto|text|json|both");
    puts("  :trace off|on|teach   change the protocol layer without reconnecting");
    puts("  :quit");
    if (a->action.count == 1) {
        printf("\nBare input is shorthand for {\"");
        peer_cstr(stdout, a->action.single_name, false);
        fputs("\": <your ", stdout);
        peer_cstr(stdout, a->action.single_type, false);
        puts("}>. A line beginning with '{' is always an exact action.");
    } else {
        puts("\nThis action has several fields, so use :form or enter an exact JSON object.");
    }
}

static command parse_command(app *a, char *line)
{
    command out;
    char   *arg;

    out.kind     = COMMAND_NONE;
    out.argument = NULL;
    if (line[0] != ':') {
        out.kind     = COMMAND_ACTION;
        out.argument = line;
        return out;
    }
    arg = strchr(line, ' ');
    if (arg != NULL) {
        *arg++ = '\0';
        while (*arg == ' ') {
            arg++;
        }
    }
    if (strcmp(line, ":q") == 0 || strcmp(line, ":quit") == 0) {
        out.kind = COMMAND_QUIT;
    } else if (strcmp(line, ":r") == 0 || strcmp(line, ":reset") == 0) {
        out.kind     = COMMAND_RESET;
        out.argument = arg;
    } else if (strcmp(line, ":form") == 0) {
        out.kind = COMMAND_FORM;
    } else if (strcmp(line, ":json") == 0) {
        if (arg == NULL || arg[0] == '\0') {
            puts("usage: :json {\"field\": value}");
        } else {
            out.kind     = COMMAND_ACTION;
            out.argument = arg;
        }
    } else if (strcmp(line, ":value") == 0) {
        if (arg == NULL) {
            puts("usage: :value VALUE");
        } else {
            out.kind     = COMMAND_ACTION;
            out.argument = arg;
        }
    } else if (strcmp(line, ":help") == 0 || strcmp(line, ":?") == 0) {
        session_help(a);
    } else if (strcmp(line, ":schema") == 0) {
        print_action_reference(a);
    } else if (strcmp(line, ":metadata") == 0) {
        print_pretty(a->metadata, 0);
        fputc('\n', stdout);
    } else if (strcmp(line, ":view") == 0) {
        if (arg == NULL) {
            puts("usage: :view auto|text|json|both");
        } else if (strcmp(arg, "auto") == 0) {
            a->cfg.view = VIEW_AUTO;
        } else if (strcmp(arg, "text") == 0) {
            a->cfg.view = VIEW_TEXT;
        } else if (strcmp(arg, "json") == 0) {
            a->cfg.view = VIEW_JSON;
        } else if (strcmp(arg, "both") == 0) {
            a->cfg.view = VIEW_BOTH;
        } else {
            puts("view must be auto, text, json, or both");
        }
    } else if (strcmp(line, ":trace") == 0) {
        if (arg == NULL || strcmp(arg, "on") == 0) {
            a->cfg.trace = true;
        } else if (strcmp(arg, "off") == 0) {
            a->cfg.trace = false;
            a->cfg.teach = false;
        } else if (strcmp(arg, "teach") == 0) {
            a->cfg.trace = true;
            a->cfg.teach = true;
        } else {
            puts("trace must be off, on, or teach");
        }
        printf("trace %s%s\n", a->cfg.trace ? "on" : "off",
               a->cfg.teach ? " (teaching)" : "");
    } else if (strcmp(line, ":state") == 0) {
        const oe_json *state = NULL;
        oe_err         e;

        trace_send(a, "state", NULL);
        e = oe_client_state(a->client, &state);
        if (e != OE_OK) {
            report_call_error("state", e, a->client);
        } else {
            if (a->cfg.trace) {
                color(a, "\033[36m");
                fputs("  <- WS  {\"type\":\"state\",\"data\":", stdout);
                (void) print_compact(a, state);
                fputs("}\n", stdout);
                color(a, "\033[0m");
            }
            if (a->cfg.teach && !a->taught_state) {
                a->taught_state = true;
                color(a, "\033[2m");
                puts("     State is a diagnostic snapshot, distinct from the observation an agent sees.");
                color(a, "\033[0m");
            }
            print_pretty(state, 0);
            fputc('\n', stdout);
        }
    } else {
        puts("Unknown command. Type :help.");
    }
    return out;
}

static bool parse_json_object(oe_arena *arena, const char *doc, oe_json **out,
                              const char *label)
{
    oe_err e = OE_OK;

    *out = oe_json_parse(arena, doc, strlen(doc), &e);
    if (e != OE_OK || oe_kind_of(*out) != OE_OBJ) {
        fprintf(stderr, "openenv: %s must be one JSON object\n", label);
        return false;
    }
    return true;
}

static bool reset_episode(app *a, const char *json, oe_result *result)
{
    oe_json *params;
    oe_err   e;

    oe_arena_reset(a->scratch);
    if (json == NULL || json[0] == '\0') {
        params = oe_json_obj(a->scratch);
    } else if (!parse_json_object(a->scratch, json, &params, "reset data")) {
        return false;
    }
    trace_send(a, "reset", params);
    e = oe_client_reset(a->client, params, result);
    if (e != OE_OK) {
        report_call_error("reset", e, a->client);
        return false;
    }
    trace_result(a, result);
    if (report_result_error(a, result)) {
        return false;
    }
    a->step  = 0;
    a->total = 0.0;
    a->done  = result->done;
    return true;
}

static bool take_action(app *a, oe_json *action, oe_result *result)
{
    oe_err e;

    trace_send(a, "step", action);
    e = oe_client_step(a->client, action, result);
    if (e != OE_OK) {
        report_call_error("step", e, a->client);
        return false;
    }
    trace_result(a, result);
    if (report_result_error(a, result)) {
        return false;
    }
    a->step++;
    a->total += reward_number(result->reward);
    a->done = result->done;
    return true;
}

static void print_welcome(const app *a)
{
    const char *name = oe_obj_get_str(a->metadata, "name", "OpenEnv environment");
    const char *desc = oe_obj_get_str(a->metadata, "description", NULL);

    color(a, "\033[1;35m");
    fputs("openenv connect", stdout);
    color(a, "\033[0m");
    fputs("  ·  ", stdout);
    color(a, "\033[1m");
    peer_cstr(stdout, name, false);
    color(a, "\033[0m");
    fputc('\n', stdout);
    if (desc != NULL) {
        peer_cstr(stdout, desc, true);
        fputc('\n', stdout);
    }
    color(a, "\033[2m");
    fputs("target: ", stdout);
    peer_cstr(stdout, a->cfg.url, false);
    puts("  ·  :help for exact JSON, forms, state, views, and tracing");
    color(a, "\033[0m");
    print_action_reference(a);
}

static bool load_discovery(app *a)
{
    const oe_json *doc = NULL;
    oe_err         e;

    e = oe_client_get(a->client, "/metadata", &doc);
    if (e != OE_OK) {
        report_call_error("GET /metadata", e, a->client);
        return false;
    }
    trace_http(a, "/metadata", doc);
    a->metadata = oe_json_dup(doc, a->keep);
    if (a->metadata == NULL) {
        fputs("openenv: metadata exceeded the CLI's 4 MiB discovery budget\n", stderr);
        return false;
    }
    e = oe_client_get(a->client, "/schema", &doc);
    if (e != OE_OK) {
        report_call_error("GET /schema", e, a->client);
        return false;
    }
    trace_http(a, "/schema", doc);
    a->schema_doc = oe_json_dup(doc, a->keep);
    if (a->schema_doc == NULL) {
        fputs("openenv: schema exceeded the CLI's 4 MiB discovery budget\n", stderr);
        return false;
    }
    a->action = describe_action(a->schema_doc);
    if (oe_kind_of(a->action.schema) != OE_OBJ ||
        oe_kind_of(a->action.properties) != OE_OBJ) {
        fputs("openenv: /schema has no action.properties object\n", stderr);
        return false;
    }
    return true;
}

static bool connect_app(app *a)
{
    oe_client_opts opts;
    oe_url_verdict verdict;
    oe_err         e;

    verdict = oe_client_url_verdict(a->cfg.url);
    if (verdict != OE_URL_OK) {
        if (verdict == OE_URL_NO_TLS) {
            fputs("openenv: this C99 client has no TLS; use a local plaintext proxy\n",
                  stderr);
        } else {
            fprintf(stderr, "openenv: malformed URL: %s\n", a->cfg.url);
        }
        return false;
    }
    if (a->cfg.wait_ms > 0) {
        e = oe_client_wait_healthy(a->cfg.url, a->cfg.wait_ms);
        if (e != OE_OK) {
            fprintf(stderr, "openenv: environment did not become healthy in %d ms: %s\n",
                    a->cfg.wait_ms, oe_err_name(e));
            return false;
        }
    }
    memset(&opts, 0, sizeof opts);
    opts.connect_timeout_ms = a->cfg.wait_ms > 0 ? a->cfg.wait_ms : 10000;
    opts.call_timeout_ms    = a->cfg.call_ms;
    e = oe_client_open(a->cfg.url, &opts, &a->client);
    if (e != OE_OK) {
        fprintf(stderr, "openenv: connection failed: %s\n", oe_err_name(e));
        return false;
    }
    return load_discovery(a);
}

static int line_session(app *a, oe_result *result)
{
    char line[CLI_LINE_MAX];

    for (;;) {
        command  cmd;
        oe_json *action = NULL;
        char     why[180];
        int      read_status;

        if (a->done) {
            color(a, "\033[33;1m");
            puts("Episode complete. :reset starts another; :quit leaves it here.");
            color(a, "\033[0m");
        }
        read_status = read_line(a, a->action.count == 1 ? "\naction> " : "\naction JSON (:form)> ",
                                line, sizeof line);
        if (read_status == 0) {
            return EXIT_OK;
        }
        if (read_status == 2) {
            continue;
        }
        cmd = parse_command(a, line);
        if (cmd.kind == COMMAND_NONE) {
            continue;
        }
        if (cmd.kind == COMMAND_QUIT) {
            return EXIT_OK;
        }
        if (cmd.kind == COMMAND_RESET) {
            if (reset_episode(a, cmd.argument != NULL ? cmd.argument : a->cfg.reset_json,
                              result)) {
                render_observation(a, result);
            }
            continue;
        }
        if (a->done) {
            puts("The server has already said done=true. Reset before another action.");
            continue;
        }
        oe_arena_reset(a->scratch);
        if (cmd.kind == COMMAND_FORM) {
            if (!action_form(a, &action)) {
                continue;
            }
        } else {
            action = parse_action_value(a, cmd.argument, why, sizeof why);
            if (action == NULL) {
                fputs("Could not build that action: ", stdout);
                peer_cstr(stdout, why, true);
                fputs(".\n", stdout);
                continue;
            }
        }
        if (!take_action(a, action, result)) {
            return EXIT_FAIL;
        }
        render_observation(a, result);
    }
}

static int key_session(app *a, oe_result *result)
{
    char line[CLI_LINE_MAX];

    for (;;) {
        int      key;
        int64_t  value;
        oe_json *action;
        char     number[64];
        char     why[180];
        command  cmd;

        if (!terminal_enable(&a->term)) {
            puts("Direct-key mode is unavailable on this input; switching to line mode.");
            return line_session(a, result);
        }
        key_help(a);
        fflush(stdout);
        key = read_key(a);
        if (key < 0) {
            terminal_disable(&a->term);
            return EXIT_OK;
        }
        if (key == 'q' || key == 'Q') {
            terminal_disable(&a->term);
            return EXIT_OK;
        }
        if (key == '?') {
            terminal_disable(&a->term);
            session_help(a);
            continue;
        }
        if (key == 't' || key == 'T') {
            a->cfg.trace = !a->cfg.trace;
            if (!a->cfg.trace) {
                a->cfg.teach = false;
            }
            terminal_disable(&a->term);
            printf("trace %s\n", a->cfg.trace ? "on" : "off");
            continue;
        }
        if (key == 'r' || key == 'R') {
            terminal_disable(&a->term);
            if (reset_episode(a, a->cfg.reset_json, result)) {
                render_observation(a, result);
            }
            continue;
        }
        if (key == '\r' || key == '\n' || key == ':') {
            int read_status;

            terminal_disable(&a->term);
            read_status = read_line(a, key == ':' ? "\n:" : "\naction or :command> ", line,
                                    sizeof line);
            if (read_status != 1) {
                continue;
            }
            if (key == ':') {
                char shifted[CLI_LINE_MAX];

                if (strlen(line) + 2 > sizeof shifted) {
                    puts("Command is too long.");
                    continue;
                }
                shifted[0] = ':';
                memcpy(shifted + 1, line, strlen(line) + 1);
                memcpy(line, shifted, strlen(shifted) + 1);
            }
            cmd = parse_command(a, line);
            if (cmd.kind == COMMAND_QUIT) {
                return EXIT_OK;
            }
            if (cmd.kind == COMMAND_RESET) {
                if (reset_episode(a, cmd.argument != NULL ? cmd.argument : a->cfg.reset_json,
                                  result)) {
                    render_observation(a, result);
                }
                continue;
            }
            if (cmd.kind == COMMAND_NONE) {
                continue;
            }
            if (a->done) {
                puts("Episode complete; press r or use :reset before another action.");
                continue;
            }
            oe_arena_reset(a->scratch);
            if (cmd.kind == COMMAND_FORM) {
                if (!action_form(a, &action)) {
                    continue;
                }
            } else {
                action = parse_action_value(a, cmd.argument, why, sizeof why);
                if (action == NULL) {
                    fputs("Could not build that action: ", stdout);
                    peer_cstr(stdout, why, true);
                    fputs(".\n", stdout);
                    continue;
                }
            }
        } else {
            if (a->done) {
                continue;
            }
            if (!key_integer(&a->action, key, &value)) {
                continue;
            }
            (void) snprintf(number, sizeof number, "%lld", (long long) value);
            oe_arena_reset(a->scratch);
            action = parse_action_value(a, number, why, sizeof why);
            if (action == NULL) {
                terminal_disable(&a->term);
                fputs("Could not build that action: ", stdout);
                peer_cstr(stdout, why, true);
                fputs(".\n", stdout);
                continue;
            }
        }
        if (!take_action(a, action, result)) {
            return EXIT_FAIL;
        }
        render_observation(a, result);
    }
}

static int connect_session(app *a)
{
    oe_result result;
    bool      keys;

    memset(&result, 0, sizeof result);
    print_welcome(a);
    if (!reset_episode(a, a->cfg.reset_json, &result)) {
        return EXIT_FAIL;
    }
    render_observation(a, &result);
    keys = a->action.count == 1 && a->action.single_type != NULL &&
           strcmp(a->action.single_type, "integer") == 0 &&
           (a->cfg.input == INPUT_KEYS ||
            (a->cfg.input == INPUT_AUTO && isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)));
    if (a->cfg.input == INPUT_KEYS && !keys) {
        puts("Direct keys need one integer action field; this schema gets the line prompt.");
    }
    if (keys) {
        return key_session(a, &result);
    }
    return line_session(a, &result);
}

static int exec_actions(app *a)
{
    oe_result result;
    int       repetition;
    int       i;

    if (a->cfg.action_count == 0) {
        fputs("openenv exec: provide at least one --step VALUE\n", stderr);
        return EXIT_USAGE;
    }
    memset(&result, 0, sizeof result);
    if (!reset_episode(a, a->cfg.reset_json, &result)) {
        return EXIT_FAIL;
    }
    render_observation(a, &result);
    for (repetition = 0; repetition < a->cfg.repeat && !a->done; repetition++) {
        for (i = 0; i < a->cfg.action_count && !a->done; i++) {
            oe_json *action;
            char     why[180];

            if (a->step >= a->cfg.max_steps) {
                printf("\nstopped at --max-steps %d (the protocol does not bound episodes)\n",
                       a->cfg.max_steps);
                return EXIT_OK;
            }
            oe_arena_reset(a->scratch);
            action = parse_action_value(a, a->cfg.actions[i], why, sizeof why);
            if (action == NULL) {
                fprintf(stderr, "openenv: --step %d: ", i + 1);
                peer_cstr(stderr, why, true);
                fputc('\n', stderr);
                return EXIT_USAGE;
            }
            if (!take_action(a, action, &result)) {
                return EXIT_FAIL;
            }
            render_observation(a, &result);
        }
    }
    return EXIT_OK;
}

static int describe_environment(app *a)
{
    if (a->cfg.exact_json) {
        oe_json *doc;

        oe_arena_reset(a->scratch);
        doc = oe_json_obj(a->scratch);
        oe_obj_set_json(doc, "metadata", a->metadata);
        oe_obj_set_json(doc, "schema", a->schema_doc);
        if (!print_compact_exact(a, doc)) {
            fputs("openenv: discovery document exceeded the printing budget\n", stderr);
            return EXIT_FAIL;
        }
        fputc('\n', stdout);
        return EXIT_OK;
    }
    color(a, "\033[1;35m");
    fputs("OpenEnv environment", stdout);
    color(a, "\033[0m");
    fputs("  ·  ", stdout);
    peer_cstr(stdout, oe_obj_get_str(a->metadata, "name", "unnamed"), false);
    fputc('\n', stdout);
    peer_cstr(stdout, oe_obj_get_str(a->metadata, "description", "No description published."),
              true);
    fputs("\n\n", stdout);
    print_action_reference(a);
    puts("\nDiscovery documents");
    fputs("  metadata version  ", stdout);
    peer_cstr(stdout, oe_obj_get_str(a->metadata, "version", "not published"), false);
    fputs("\n  action title      ", stdout);
    peer_cstr(stdout, oe_obj_get_str(a->action.schema, "title", "not published"), false);
    fputs("\n  observation title ", stdout);
    peer_cstr(stdout,
              oe_obj_get_str(oe_obj_get(a->schema_doc, "observation"), "title",
                             "not published"),
              false);
    fputs("\n  state title       ", stdout);
    peer_cstr(stdout,
              oe_obj_get_str(oe_obj_get(a->schema_doc, "state"), "title", "not published"),
              false);
    fputc('\n', stdout);
    puts("\nUse --json for the exact documents, or `openenv connect URL` to begin.");
    return EXIT_OK;
}

static void doctor_ok(const char *check, const char *detail)
{
    printf("  ok  %-12s %s\n", check, detail);
}

static int doctor_environment(app *a)
{
    oe_result      result;
    const oe_json *state = NULL;
    const char    *name;
    oe_err         e;
    char           detail[96];

    memset(&result, 0, sizeof result);
    color(a, "\033[1;35m");
    fputs("openenv doctor", stdout);
    color(a, "\033[0m");
    fputs("  ·  ", stdout);
    peer_cstr(stdout, a->cfg.url, false);
    fputc('\n', stdout);

    doctor_ok("URL", "accepted by the plaintext client");
    doctor_ok("health", "GET /health became ready");
    doctor_ok("WebSocket", "WS /ws connected");
    name = oe_obj_get_str(a->metadata, "name", "unnamed environment");
    fputs("  ok  metadata     ", stdout);
    peer_cstr(stdout, name, false);
    fputc('\n', stdout);
    (void) snprintf(detail, sizeof detail, "%lu action field%s published",
                    (unsigned long) a->action.count, a->action.count == 1 ? "" : "s");
    doctor_ok("schema", detail);

    if (!reset_episode(a, a->cfg.reset_json, &result)) {
        return EXIT_FAIL;
    }
    doctor_ok("reset", result.done ? "observation received (already done)"
                                    : "observation received");

    trace_send(a, "state", NULL);
    e = oe_client_state(a->client, &state);
    if (e != OE_OK) {
        report_call_error("state", e, a->client);
        return EXIT_FAIL;
    }
    if (a->cfg.trace) {
        color(a, "\033[36m");
        fputs("  <- WS  {\"type\":\"state\",\"data\":", stdout);
        (void) print_compact(a, state);
        fputs("}\n", stdout);
        color(a, "\033[0m");
    }
    doctor_ok("state", "snapshot received");
    puts("\nAll generic client checks passed. No step was guessed or sent.");
    return EXIT_OK;
}

static bool number_option(const char *text, int minimum, int maximum, int *out)
{
    char *end = NULL;
    long  value;

    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < minimum || value > maximum) {
        return false;
    }
    *out = (int) value;
    return true;
}

static const char *option_value(int argc, char **argv, int *index)
{
    if (*index + 1 >= argc) {
        return NULL;
    }
    (*index)++;
    return argv[*index];
}

static bool set_view(config *cfg, const char *name)
{
    if (strcmp(name, "auto") == 0) {
        cfg->view = VIEW_AUTO;
    } else if (strcmp(name, "text") == 0) {
        cfg->view = VIEW_TEXT;
    } else if (strcmp(name, "json") == 0) {
        cfg->view = VIEW_JSON;
    } else if (strcmp(name, "both") == 0) {
        cfg->view = VIEW_BOTH;
    } else {
        return false;
    }
    return true;
}

/* Return 1 for a complete configuration, 0 after --help/--version, and -1 for
 * a usage error. Subcommands are optional so the shortest useful invocation is
 * simply `openenv URL`. */
static int parse_options(int argc, char **argv, config *cfg)
{
    bool have_url = false;
    int  i;

    memset(cfg, 0, sizeof *cfg);
    cfg->mode      = MODE_CONNECT;
    cfg->view      = VIEW_AUTO;
    cfg->input     = INPUT_AUTO;
    cfg->url       = "http://127.0.0.1:8000";
    cfg->repeat    = 1;
    cfg->max_steps = 1000;
    cfg->wait_ms   = 5000;
    cfg->call_ms   = 60000;
    cfg->color     = isatty(STDOUT_FILENO) && getenv("NO_COLOR") == NULL;

    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char *value;

        if (i == 1 && strcmp(arg, "connect") == 0) {
            cfg->mode = MODE_CONNECT;
        } else if (i == 1 && strcmp(arg, "describe") == 0) {
            cfg->mode = MODE_DESCRIBE;
        } else if (i == 1 && strcmp(arg, "exec") == 0) {
            cfg->mode = MODE_EXEC;
        } else if (i == 1 && strcmp(arg, "doctor") == 0) {
            cfg->mode = MODE_DOCTOR;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(arg, "--version") == 0) {
            printf("openenv %s\n", oe_version());
            return 0;
        } else if (strcmp(arg, "--self-test") == 0) {
            cfg->self_test = true;
        } else if (strcmp(arg, "-v") == 0 || strcmp(arg, "--trace") == 0) {
            cfg->trace = true;
        } else if (strcmp(arg, "-vv") == 0 || strcmp(arg, "--teach") == 0) {
            cfg->trace = true;
            cfg->teach = true;
        } else if (strcmp(arg, "--scroll") == 0) {
            cfg->scroll = true;
        } else if (strcmp(arg, "--no-color") == 0) {
            cfg->color = false;
        } else if (strcmp(arg, "--keys") == 0) {
            cfg->input = INPUT_KEYS;
        } else if (strcmp(arg, "--line") == 0) {
            cfg->input = INPUT_LINE;
        } else if (strcmp(arg, "--json") == 0) {
            cfg->exact_json = true;
        } else if (strcmp(arg, "--view") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || !set_view(cfg, value)) {
                fputs("openenv: --view must be auto, text, json, or both\n", stderr);
                return -1;
            }
        } else if (strcmp(arg, "--reset") == 0) {
            cfg->reset_json = option_value(argc, argv, &i);
            if (cfg->reset_json == NULL) {
                fputs("openenv: --reset needs a JSON object\n", stderr);
                return -1;
            }
        } else if (strcmp(arg, "-s") == 0 || strcmp(arg, "--step") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || cfg->action_count == CLI_ACTION_MAX) {
                fputs("openenv: --step needs a value (at most 256 steps)\n", stderr);
                return -1;
            }
            cfg->actions[cfg->action_count++] = value;
        } else if (strcmp(arg, "--repeat") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || !number_option(value, 1, 1000000, &cfg->repeat)) {
                fputs("openenv: --repeat must be an integer from 1 to 1000000\n", stderr);
                return -1;
            }
        } else if (strcmp(arg, "--max-steps") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || !number_option(value, 1, 100000000, &cfg->max_steps)) {
                fputs("openenv: --max-steps must be a positive integer\n", stderr);
                return -1;
            }
        } else if (strcmp(arg, "--wait-ms") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || !number_option(value, 0, 3600000, &cfg->wait_ms)) {
                fputs("openenv: --wait-ms must be an integer from 0 to 3600000\n", stderr);
                return -1;
            }
        } else if (strcmp(arg, "--call-ms") == 0) {
            value = option_value(argc, argv, &i);
            if (value == NULL || !number_option(value, 1, 3600000, &cfg->call_ms)) {
                fputs("openenv: --call-ms must be an integer from 1 to 3600000\n", stderr);
                return -1;
            }
        } else if (arg[0] == '-') {
            fprintf(stderr, "openenv: unknown option: %s\n", arg);
            return -1;
        } else if (!have_url && !((i == 1) &&
                                  (strcmp(arg, "connect") == 0 ||
                                   strcmp(arg, "describe") == 0 ||
                                   strcmp(arg, "exec") == 0 ||
                                   strcmp(arg, "doctor") == 0))) {
            cfg->url = arg;
            have_url = true;
        } else {
            fprintf(stderr, "openenv: unexpected argument: %s\n", arg);
            return -1;
        }
    }
    if (cfg->exact_json && cfg->mode != MODE_DESCRIBE) {
        fputs("openenv: --json is for `openenv describe`; use --view json in connect\n",
              stderr);
        return -1;
    }
    if (cfg->exact_json && cfg->trace) {
        fputs("openenv: --json and tracing cannot share stdout; choose one\n", stderr);
        return -1;
    }
    if (cfg->mode == MODE_EXEC && cfg->action_count == 0) {
        fputs("openenv exec: provide at least one --step VALUE\n", stderr);
        return -1;
    }
    if (cfg->mode != MODE_EXEC && cfg->action_count != 0) {
        fputs("openenv: --step belongs to `openenv exec`\n", stderr);
        return -1;
    }
    if (cfg->mode == MODE_DOCTOR && cfg->wait_ms == 0) {
        fputs("openenv doctor: --wait-ms must be positive so /health is checked\n", stderr);
        return -1;
    }
    return 1;
}

static int self_test(void)
{
    static const char schema_text[] =
        "{\"action\":{\"type\":\"object\",\"properties\":{"
        "\"metadata\":{\"type\":\"object\"},"
        "\"move\":{\"type\":\"integer\","
        "\"description\":\"0 up, 1 right, 2 down, 3 left\"}}}}";
    app            a;
    oe_err         e = OE_OK;
    oe_json       *schema;
    oe_json       *action;
    int64_t        value = -1;
    char           why[160];
    int            checks = 0;

#define CLI_CHECK(test)                                                                    \
    do {                                                                                   \
        checks++;                                                                          \
        if (!(test)) {                                                                     \
            fprintf(stderr, "openenv cli self-test: check %d failed: %s\n", checks, #test); \
            oe_arena_free(a.scratch);                                                      \
            return EXIT_FAIL;                                                              \
        }                                                                                  \
    } while (0)

    memset(&a, 0, sizeof a);
    a.scratch = oe_arena_new(4096, CLI_SCRATCH_MAX);
    if (a.scratch == NULL) {
        return EXIT_FAIL;
    }
    schema   = oe_json_parse(a.scratch, schema_text, sizeof schema_text - 1, &e);
    a.action = describe_action(schema);
    CLI_CHECK(e == OE_OK);
    CLI_CHECK(a.action.count == 1);
    CLI_CHECK(strcmp(a.action.single_name, "move") == 0);
    CLI_CHECK(key_integer(&a.action, 1000, &value) && value == 3);
    CLI_CHECK(key_integer(&a.action, 'w', &value) && value == 0);
    action = parse_action_value(&a, "2", why, sizeof why);
    CLI_CHECK(action != NULL);
    CLI_CHECK(oe_obj_get_int(action, "move", -1) == 2);
    CLI_CHECK(parse_action_value(&a, "true", why, sizeof why) == NULL);
    action = parse_action_value(&a, "  {\"move\":3}", why, sizeof why);
    CLI_CHECK(action != NULL && oe_obj_get_int(action, "move", -1) == 3);
    CLI_CHECK(described_integer("10 stay", "stay", &value) && value == 10);
    CLI_CHECK(!described_integer("nothing encoded", "left", &value));
    oe_arena_free(a.scratch);
    printf("openenv cli self-test: ok (%d checks)\n", checks);
    return EXIT_OK;
#undef CLI_CHECK
}

static int finish_app(app *a, int status)
{
    terminal_disable(&a->term);
    if (a->client != NULL) {
        if (a->cfg.trace) {
            color(a, "\033[36m");
            puts("\n  -> WS  {\"type\":\"close\"}");
            color(a, "\033[0m");
        }
        if (a->cfg.teach) {
            color(a, "\033[2m");
            puts("\n     Closing sends {\"type\":\"close\"}. It is the one OpenEnv message whose");
            puts("     successful answer is silence, so the client waits for no reply.");
            color(a, "\033[0m");
        }
        oe_client_close(a->client);
    }
    oe_arena_free(a->printing);
    oe_arena_free(a->scratch);
    oe_arena_free(a->keep);
    if (interrupted) {
        fputc('\n', stdout);
        return 130;
    }
    return status;
}

int main(int argc, char **argv)
{
    app              a;
    struct sigaction action;
    char             short_url[512];
    int              parsed;
    int              status = EXIT_FAIL;

    memset(&a, 0, sizeof a);
    parsed = parse_options(argc, argv, &a.cfg);
    if (parsed <= 0) {
        return parsed == 0 ? EXIT_OK : EXIT_USAGE;
    }
    if (a.cfg.self_test) {
        return self_test();
    }
    if (a.cfg.url[0] == ':') {
        int n = snprintf(short_url, sizeof short_url, "http://127.0.0.1%s", a.cfg.url);

        if (n < 0 || (size_t) n >= sizeof short_url) {
            fputs("openenv: shorthand URL is too long\n", stderr);
            return EXIT_USAGE;
        }
        a.cfg.url = short_url;
    }
    a.keep     = oe_arena_new(65536, CLI_KEEP_MAX);
    a.scratch  = oe_arena_new(65536, CLI_SCRATCH_MAX);
    a.printing = oe_arena_new(65536, CLI_PRINT_MAX);
    if (a.keep == NULL || a.scratch == NULL || a.printing == NULL) {
        fputs("openenv: could not allocate bounded working arenas\n", stderr);
        return finish_app(&a, EXIT_FAIL);
    }
    memset(&action, 0, sizeof action);
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    (void) sigaction(SIGINT, &action, NULL);
    (void) sigaction(SIGTERM, &action, NULL);
    (void) sigaction(SIGHUP, &action, NULL);

    if (!connect_app(&a)) {
        return finish_app(&a, EXIT_FAIL);
    }
    switch (a.cfg.mode) {
    case MODE_CONNECT:
        status = connect_session(&a);
        break;
    case MODE_DESCRIBE:
        status = describe_environment(&a);
        break;
    case MODE_EXEC:
        status = exec_actions(&a);
        break;
    case MODE_DOCTOR:
        status = doctor_environment(&a);
        break;
    }
    return finish_app(&a, status);
}
