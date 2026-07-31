/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* mathlab.c — the independent reader for the eight math environments. It sees
 * only input_text, parses the printed Data line or proof rules, recomputes the
 * answer, and submits it over a real WebSocket. Every sampled task is reset a
 * second time to check determinism, deliberately answered wrong to check that
 * reward discriminates, and stepped past done to check terminal freezing. */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include <openenv/openenv.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MATH_TEXT_MAX 1536
#define MATH_ANS_MAX   256
#define MATH_TASKS_DEFAULT 300
#define MATH_TASKS_MAX    3000
#define MATH_PER_LEVEL_MAX (MATH_TASKS_MAX / 3)
#define HEALTH_PROBE_MS 250
#define HEALTH_WAIT_MS 5000
#define DASH "\xe2\x80\x94"
#define DOT  "\xc2\xb7"

typedef bool (*solve_fn)(const char *, char *, size_t);

typedef struct {
    const char *task;
    const char *env_name;
    const char *lesson;
    solve_fn    solve;
} family;

typedef struct {
    oe_client *client;
    char       fault[256];
    long       resets;
    long       steps;
} session;

static bool parse_i64(const char *s, int64_t lo, int64_t hi, int64_t *out)
{
    int64_t v = 0;
    size_t  i;

    if (s == NULL || *s == '\0') {
        return false;
    }
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9' || v > (INT64_MAX - 9) / 10) {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    if (v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

static const char *after(const char *text, const char *key)
{
    const char *p = strstr(text, key);

    return p == NULL ? NULL : p + strlen(key);
}

static bool read_int(const char *p, int *out, const char **end)
{
    int sign = 1;
    int v    = 0;

    if (p == NULL) {
        return false;
    }
    if (*p == '-') {
        sign = -1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    if (*p < '0' || *p > '9') {
        return false;
    }
    while (*p >= '0' && *p <= '9') {
        if (v > 100000000) {
            return false;
        }
        v = v * 10 + (*p - '0');
        p++;
    }
    *out = sign * v;
    if (end != NULL) {
        *end = p;
    }
    return true;
}

static bool keyed(const char *text, const char *key, int *out)
{
    const char *found = NULL;
    const char *p     = text;
    size_t      n     = strlen(key);

    while ((p = strstr(p, key)) != NULL) {
        found = p + n;
        p += n;
    }
    return read_int(found, out, NULL);
}

static int gcd_int(int a, int b)
{
    while (b != 0) {
        int r = a % b;

        a = b;
        b = r;
    }
    return a < 0 ? -a : a;
}

static int choose_int(int n, int k)
{
    int64_t v = 1;
    int     i;

    if (k < 0 || k > n) {
        return 0;
    }
    if (k > n - k) {
        k = n - k;
    }
    for (i = 1; i <= k; i++) {
        v = v * (n - k + i) / i;
    }
    return (int) v;
}

static void answer_fraction(char *out, size_t cap, const char *lead, int p, int q)
{
    int g = gcd_int(p, q);

    (void) snprintf(out, cap, "%s%d/%d", lead, p / g, q / g);
}

static uint64_t fnv1a(const char *s)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    size_t   i;

    for (i = 0; s[i] != '\0'; i++) {
        h ^= (uint64_t) (unsigned char) s[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

static double now_s(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double) ts.tv_sec + (double) ts.tv_nsec / 1000000000.0;
}

static void fail(session *s, const char *why)
{
    if (s->fault[0] == '\0') {
        (void) snprintf(s->fault, sizeof s->fault, "%s",
                        why == NULL || *why == '\0' ? "no message" : why);
    }
}

static bool call_ok(session *s, oe_err e, const oe_result *r)
{
    if (e != OE_OK) {
        const char *msg = oe_client_error(s->client);

        fail(s, msg == NULL || *msg == '\0' ? oe_err_name(e) : msg);
        return false;
    }
    if (r != NULL && r->error != OE_WSERR_NONE) {
        fail(s, r->message);
        return false;
    }
    return true;
}

static const oe_json *reset_task(session *s, int64_t seed, int difficulty)
{
    oe_json  *params = oe_json_obj(oe_client_arena(s->client));
    oe_result r;

    memset(&r, 0, sizeof r);
    oe_obj_set_int(params, "seed", seed);
    oe_obj_set_int(params, "difficulty", difficulty);
    if (!call_ok(s, oe_client_reset(s->client, params, &r), &r)) {
        return NULL;
    }
    s->resets++;
    return r.observation;
}

static bool answer_task(session *s, const char *answer, oe_result *out)
{
    oe_json *action = oe_json_obj(oe_client_arena(s->client));

    memset(out, 0, sizeof *out);
    oe_obj_set_str(action, "answer", answer);
    if (!call_ok(s, oe_client_step(s->client, action, out), out)) {
        return false;
    }
    s->steps++;
    return true;
}

static bool adversarial_preflight(session *s, int64_t seed)
{
    char      long_answer[512];
    oe_json  *action;
    oe_result result;
    oe_err    e;

    if (reset_task(s, seed, 1) == NULL) {
        return false;
    }
    action = oe_json_obj(oe_client_arena(s->client));
    oe_obj_set_int(action, "answer", 7);
    memset(&result, 0, sizeof result);
    e = oe_client_step(s->client, action, &result);
    s->steps++;
    if (e != OE_OK || result.error != OE_WSERR_VALIDATION_ERROR) {
        fail(s, "an integer answer was not rejected as a recoverable validation error");
        return false;
    }

    memset(long_answer, 'x', sizeof long_answer - 1);
    long_answer[sizeof long_answer - 1] = '\0';
    if (reset_task(s, seed, 1) == NULL
        || !answer_task(s, long_answer, &result) || !result.done
        || result.reward.tag != OE_R_INT || result.reward.as.i != 0) {
        fail(s, "an oversized answer was not safely rejected with reward zero");
        return false;
    }
    printf("preflight integer answer rejected " DOT
           " 511-byte answer safely scored 0\n\n");
    return true;
}

static bool copy_field(char *dst, size_t cap, const oe_json *obs, const char *key)
{
    const char *src = oe_obj_get_str(obs, key, "");
    size_t      n   = strlen(src);

    if (n >= cap) {
        return false;
    }
    memcpy(dst, src, n + 1);
    return true;
}

/* --- eight solvers: every one starts at the rendered Data line ------------ */

static bool solve_measure(const char *t, char *out, size_t cap)
{
    int answer;

    if (strstr(t, "kind=rate;") != NULL) {
        int rate, elapsed, idle;

        if (!keyed(t, "rate=", &rate) || !keyed(t, "elapsed=", &elapsed)
            || !keyed(t, "idle=", &idle)) {
            return false;
        }
        answer = rate * (elapsed - idle);
        (void) snprintf(out, cap, "FINAL: %d L", answer);
        return true;
    }
    if (strstr(t, "kind=scale;") != NULL) {
        int amount, base, target;

        if (!keyed(t, "amount=", &amount) || !keyed(t, "base=", &base)
            || !keyed(t, "target=", &target) || base == 0) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d g", amount * target / base);
        return true;
    }
    if (strstr(t, "kind=conversion;") != NULL) {
        int speed, hours, minutes, pause;

        if (!keyed(t, "speed=", &speed) || !keyed(t, "hours=", &hours)
            || !keyed(t, "minutes=", &minutes) || !keyed(t, "pause=", &pause)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d km",
                        speed * (hours * 60 + minutes - pause) / 60);
        return true;
    }
    return false;
}

static bool solve_algebra(const char *t, char *out, size_t cap)
{
    int a, b, c;

    if (strstr(t, "kind=linear;") != NULL) {
        if (!keyed(t, "a=", &a) || !keyed(t, "b=", &b) || !keyed(t, "c=", &c)
            || a == 0 || (c - b) % a != 0) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: x=%d", (c - b) / a);
        return true;
    }
    if (strstr(t, "kind=system;") != NULL) {
        int d, e, f, det, xnum, ynum;

        if (!keyed(t, "a=", &a) || !keyed(t, "b=", &b) || !keyed(t, "c=", &c)
            || !keyed(t, "d=", &d) || !keyed(t, "e=", &e)
            || !keyed(t, "f=", &f)) {
            return false;
        }
        det  = a * d - b * c;
        xnum = e * d - b * f;
        ynum = a * f - e * c;
        if (det == 0 || xnum % det != 0 || ynum % det != 0) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: x=%d, y=%d", xnum / det, ynum / det);
        return true;
    }
    if (strstr(t, "kind=quadratic;") != NULL) {
        int r1 = 0, r2 = 0, roots = 0, x;

        if (!keyed(t, "B=", &b) || !keyed(t, "C=", &c)) {
            return false;
        }
        for (x = -100; x <= 100; x++) {
            if (x * x + b * x + c == 0) {
                if (roots == 0) {
                    r1 = x;
                } else if (roots == 1) {
                    r2 = x;
                }
                roots++;
            }
        }
        if (roots != 2) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: x={%d,%d}", r1, r2);
        return true;
    }
    return false;
}

static bool solve_change(const char *t, char *out, size_t cap)
{
    int a, b;

    if (strstr(t, "kind=derivative;") != NULL) {
        int c, at;

        if (!keyed(t, "a=", &a) || !keyed(t, "b=", &b) || !keyed(t, "c=", &c)
            || !keyed(t, "at=", &at)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d",
                        3 * a * at * at + 2 * b * at + c);
        return true;
    }
    if (strstr(t, "kind=integral;") != NULL) {
        int upper;

        if (!keyed(t, "a=", &a) || !keyed(t, "b=", &b)
            || !keyed(t, "upper=", &upper)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d",
                        a * upper * upper / 2 + b * upper);
        return true;
    }
    if (strstr(t, "kind=maximum;") != NULL) {
        int peak, center;

        if (!keyed(t, "peak=", &peak) || !keyed(t, "center=", &center)) {
            return false;
        }
        (void) snprintf(out, cap, "ARGMAX: %d; MAXIMUM: %d", center, peak);
        return true;
    }
    return false;
}

static bool solve_space(const char *t, char *out, size_t cap)
{
    int a, b, c, d;

    if (strstr(t, "kind=distance2;") != NULL) {
        int x1, y1, x2, y2;

        if (!keyed(t, "x1=", &x1) || !keyed(t, "y1=", &y1)
            || !keyed(t, "x2=", &x2) || !keyed(t, "y2=", &y2)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d",
                        (x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1));
        return true;
    }
    if (strstr(t, "kind=image;") != NULL) {
        int x, y;

        if (!keyed(t, "a=", &a) || !keyed(t, "b=", &b) || !keyed(t, "c=", &c)
            || !keyed(t, "d=", &d) || !keyed(t, "x=", &x)
            || !keyed(t, "y=", &y)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: (%d,%d)", a * x + b * y, c * x + d * y);
        return true;
    }
    if (strstr(t, "kind=area_image;") != NULL) {
        int width, height, det;

        if (!keyed(t, "width=", &width) || !keyed(t, "height=", &height)
            || !keyed(t, "a=", &a) || !keyed(t, "b=", &b)
            || !keyed(t, "c=", &c) || !keyed(t, "d=", &d)) {
            return false;
        }
        det = a * d - b * c;
        if (det < 0) {
            det = -det;
        }
        (void) snprintf(out, cap, "FINAL: %d", width * height * det);
        return true;
    }
    return false;
}

static bool solve_discrete(const char *t, char *out, size_t cap)
{
    if (strstr(t, "kind=recurrence;") != NULL) {
        int first, mul, add, index, i;

        if (!keyed(t, "first=", &first) || !keyed(t, "mul=", &mul)
            || !keyed(t, "add=", &add) || !keyed(t, "index=", &index)) {
            return false;
        }
        for (i = 0; i < index; i++) {
            first = mul * first + add;
        }
        (void) snprintf(out, cap, "FINAL: %d", first);
        return true;
    }
    if (strstr(t, "kind=path;") != NULL) {
        const char *p = after(t, "edges=");
        int         nodes;
        int         weight[7][7];
        int         dist[7];
        int         i;
        int         j;

        if (!keyed(t, "nodes=", &nodes) || nodes < 2 || nodes > 7 || p == NULL) {
            return false;
        }
        memset(weight, 0, sizeof weight);
        for (i = 0; i < nodes; i++) {
            dist[i] = 1000000;
        }
        while (*p != ';') {
            const char *edge = p;
            const char *next;
            int from, to, w;

            if (*edge < 'A' || *edge >= 'A' + nodes || edge[1] != '>'
                || edge[2] < 'A' || edge[2] >= 'A' + nodes || edge[3] != ':'
                || !read_int(edge + 4, &w, &next)) {
                return false;
            }
            from = *edge - 'A';
            to   = edge[2] - 'A';
            if (from >= to || w <= 0) {
                return false;
            }
            weight[from][to] = w;
            p = next;
            if (*p == ',') {
                p++;
            } else if (*p != ';') {
                return false;
            }
        }
        dist[0] = 0;
        for (i = 0; i < nodes; i++) {
            for (j = i + 1; j < nodes; j++) {
                if (weight[i][j] > 0 && dist[j] > dist[i] + weight[i][j]) {
                    dist[j] = dist[i] + weight[i][j];
                }
            }
        }
        if (dist[nodes - 1] >= 1000000) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d", dist[nodes - 1]);
        return true;
    }
    if (strstr(t, "kind=choose;") != NULL) {
        int n, k, required;

        if (!keyed(t, "n=", &n) || !keyed(t, "k=", &k)
            || !keyed(t, "required=", &required)) {
            return false;
        }
        (void) snprintf(out, cap, "FINAL: %d",
                        choose_int(n - required, k - required));
        return true;
    }
    return false;
}

static bool read_list(const char *p, int *v, int count)
{
    int i;

    for (i = 0; i < count; i++) {
        if (!read_int(p, &v[i], &p)) {
            return false;
        }
        if (i + 1 < count && *p++ != ',') {
            return false;
        }
    }
    return true;
}

static bool solve_chance(const char *t, char *out, size_t cap)
{
    int red, blue;

    if (!keyed(t, "; red=", &red) || !keyed(t, "; blue=", &blue)) {
        return false;
    }
    if (strstr(t, "kind=one;") != NULL) {
        answer_fraction(out, cap, "FINAL: ", red, red + blue);
        return true;
    }
    if (strstr(t, "kind=two_red;") != NULL) {
        answer_fraction(out, cap, "FINAL: ", choose_int(red, 2),
                        choose_int(red + blue, 2));
        return true;
    }
    if (strstr(t, "kind=conditional;") != NULL) {
        int green;
        int total;

        if (!keyed(t, "; green=", &green)) {
            return false;
        }
        total = red + blue + green;
        answer_fraction(out, cap, "FINAL: ", choose_int(red, 2) * green,
                        choose_int(total, 3) - choose_int(red + blue, 3));
        return true;
    }
    return false;
}

static void sort_ints(int *v, int n)
{
    int i;

    for (i = 1; i < n; i++) {
        int held = v[i];
        int j    = i - 1;

        while (j >= 0 && v[j] > held) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = held;
    }
}

static bool solve_evidence(const char *t, char *out, size_t cap)
{
    if (strstr(t, "kind=rate;") != NULL) {
        const char *p;
        int         periods;
        int         total_r[2] = { 0, 0 };
        int         total_n[2] = { 0, 0 };
        int         g;
        int         i;
        int         winner;
        int         div;

        if (!keyed(t, "periods=", &periods) || periods < 2 || periods > 3) {
            return false;
        }
        for (g = 0; g < 2; g++) {
            p = after(t, g == 0 ? "N=" : "S=");
            if (p == NULL) {
                return false;
            }
            for (i = 0; i < periods; i++) {
                int r, n;

                if (!read_int(p, &r, &p) || *p++ != '/' || !read_int(p, &n, &p)) {
                    return false;
                }
                total_r[g] += r;
                total_n[g] += n;
                if (i + 1 < periods && *p++ != ',') {
                    return false;
                }
            }
        }
        winner = total_r[0] * total_n[1] < total_r[1] * total_n[0] ? 0 : 1;
        div    = gcd_int(total_r[winner], total_n[winner]);
        (void) snprintf(out, cap, "GROUP: %s; RATE: %d/%d",
                        winner == 0 ? "North" : "South", total_r[winner] / div,
                        total_n[winner] / div);
        return true;
    }
    if (strstr(t, "kind=weighted;") != NULL) {
        int value[3], count[3], total = 0, denom = 0, i;

        if (!read_list(after(t, "values="), value, 3)
            || !read_list(after(t, "counts="), count, 3)) {
            return false;
        }
        for (i = 0; i < 3; i++) {
            total += value[i] * count[i];
            denom += count[i];
        }
        answer_fraction(out, cap, "FINAL: ", total, denom);
        return true;
    }
    if (strstr(t, "kind=median;") != NULL) {
        const char *p = after(t, "values=");
        int         v[7];
        int         n = 0;

        if (p == NULL) {
            return false;
        }
        while (*p != ';') {
            if (strncmp(p, "NA", 2) == 0) {
                p += 2;
            } else {
                if (n >= 7 || !read_int(p, &v[n], &p)) {
                    return false;
                }
                n++;
            }
            if (*p == ',') {
                p++;
            } else if (*p != ';') {
                return false;
            }
        }
        if (n != 7) {
            return false;
        }
        sort_ints(v, n);
        (void) snprintf(out, cap, "FINAL: %d", v[3]);
        return true;
    }
    return false;
}

static bool solve_reason(const char *t, char *out, size_t cap)
{
    unsigned char p1[6], p2[6], conclusion[6], value[7], fact[7], applied[6];
    const char   *p = after(t, "Rules:\n");
    const char   *facts_at = after(t, "Facts: ");
    const char   *claim_at = after(t, "Claim: ");
    int           atoms;
    int           rules;
    int           claim;
    int           i;
    int           pass;
    size_t        at;

    if (p == NULL || facts_at == NULL || claim_at == NULL
        || !keyed(t, "rules=", &rules)
        || rules < 1 || rules > 6) {
        return false;
    }
    {
        const char *q = after(t, "atoms=A-");

        if (q == NULL || *q < 'A' || *q > 'G') {
            return false;
        }
        atoms = *q - 'A' + 1;
    }
    if (*claim_at < 'A' || *claim_at >= 'A' + atoms) {
        return false;
    }
    claim = *claim_at - 'A';
    memset(fact, 0, sizeof fact);
    while (*facts_at != '\n') {
        if (*facts_at < 'A' || *facts_at >= 'A' + atoms) {
            return false;
        }
        fact[*facts_at - 'A'] = 1;
        facts_at++;
        if (*facts_at == '\n') {
            break;
        }
        if (facts_at[0] != ',' || facts_at[1] != ' ') {
            return false;
        }
        facts_at += 2;
    }
    memset(value, 0, sizeof value);
    memset(applied, 0, sizeof applied);
    memcpy(value, fact, (size_t) atoms);

    for (i = 0; i < rules; i++) {
        char expected[16];
        int  wrote = snprintf(expected, sizeof expected, "  r%d: ", i + 1);

        if (wrote < 0 || strncmp(p, expected, (size_t) wrote) != 0) {
            return false;
        }
        p += wrote;
        if (*p < 'A' || *p >= 'A' + atoms) {
            return false;
        }
        p1[i] = (unsigned char) (*p++ - 'A');
        p2[i] = 255;
        if (strncmp(p, " & ", 3) == 0) {
            p += 3;
            if (*p < 'A' || *p >= 'A' + atoms) {
                return false;
            }
            p2[i] = (unsigned char) (*p++ - 'A');
        }
        if (strncmp(p, " -> ", 4) != 0) {
            return false;
        }
        p += 4;
        if (*p < 'A' || *p >= 'A' + atoms || p[1] != '\n') {
            return false;
        }
        conclusion[i] = (unsigned char) (*p++ - 'A');
        p++;
    }

    for (pass = 0; pass < rules; pass++) {
        bool moved = false;

        for (i = 0; i < rules; i++) {
            bool ready = value[p1[i]] != 0
                         && (p2[i] == 255 || value[p2[i]] != 0);

            if (ready && value[conclusion[i]] == 0) {
                value[conclusion[i]] = 1;
                applied[i]           = 1;
                moved                = true;
            }
        }
        if (!moved) {
            break;
        }
    }
    if (value[claim] != 0) {
        at = (size_t) snprintf(out, cap, "PROOF: ");
        memcpy(value, fact, (size_t) atoms);
        for (pass = 0; pass < rules && value[claim] == 0; pass++) {
            for (i = 0; i < rules && value[claim] == 0; i++) {
                bool ready = applied[i] != 0 && value[p1[i]] != 0
                             && (p2[i] == 255 || value[p2[i]] != 0)
                             && value[conclusion[i]] == 0;

                if (ready) {
                    int wrote = snprintf(out + at, cap - at, "%sr%d",
                                         at > strlen("PROOF: ") ? "," : "", i + 1);

                    if (wrote < 0 || (size_t) wrote >= cap - at) {
                        return false;
                    }
                    at += (size_t) wrote;
                    value[conclusion[i]] = 1;
                }
            }
        }
        return value[claim] != 0;
    }

    at = (size_t) snprintf(out, cap, "COUNTERMODEL: ");
    for (i = 0; i < atoms; i++) {
        int wrote = snprintf(out + at, cap - at, "%s%c=%d", i == 0 ? "" : ",",
                             (char) ('A' + i), value[i]);

        if (wrote < 0 || (size_t) wrote >= cap - at) {
            return false;
        }
        at += (size_t) wrote;
    }
    return true;
}

static const family FAMILIES[] = {
    { "measure", "MeasureEnvironment", "quantities, units, and practical models",
      solve_measure },
    { "algebra", "AlgebraEnvironment", "expressions and complete solution sets",
      solve_algebra },
    { "change", "ChangeEnvironment", "functions, rates, accumulation, and extrema",
      solve_change },
    { "space", "SpaceEnvironment", "coordinates and linear transformations",
      solve_space },
    { "discrete", "DiscreteEnvironment", "recurrences, finite structures, and counts",
      solve_discrete },
    { "chance", "ChanceEnvironment", "finite probability and conditioning",
      solve_chance },
    { "evidence", "EvidenceEnvironment", "tables, aggregation, and statistics",
      solve_evidence },
    { "reason", "ReasonEnvironment", "checked proof or countermodel certificates",
      solve_reason }
};

#define FAMILY_COUNT ((int) (sizeof FAMILIES / sizeof FAMILIES[0]))

static bool run_family(session *s, const family *f, long tasks, int64_t base)
{
    static uint64_t hashes[MATH_PER_LEVEL_MAX];
    long            per = tasks / 3;
    long            exact = 0;
    long            wrong = 0;
    long            repeats = 0;
    bool            entropy_ok = true;
    double          started = now_s();
    int             level;

    printf("preset  tasks   exact   wrong accepted   repeats\n");
    for (level = 1; level <= 3; level++) {
        long level_exact = 0;
        long level_wrong = 0;
        long level_repeats = 0;
        long i;

        for (i = 0; i < per; i++) {
            char           text[MATH_TEXT_MAX];
            char           again[MATH_TEXT_MAX];
            char           terminal[MATH_TEXT_MAX];
            char           reveal[MATH_ANS_MAX];
            char           answer[MATH_ANS_MAX];
            char           near_miss[MATH_ANS_MAX + 16];
            const oe_json *obs;
            oe_result      result;
            long           j;

            obs = reset_task(s, base + i, level);
            if (obs == NULL || !copy_field(text, sizeof text, obs, "input_text")) {
                fail(s, "reset did not provide bounded input_text");
                return false;
            }
            if (oe_obj_get_str(obs, "answer", "")[0] != '\0'
                || !f->solve(text, answer, sizeof answer)) {
                fail(s, "the text did not parse, or revealed its answer before done");
                return false;
            }
            hashes[i] = fnv1a(text);
            for (j = 0; j < i; j++) {
                if (hashes[j] == hashes[i]) {
                    level_repeats++;
                    break;
                }
            }
            if (!answer_task(s, answer, &result) || !result.done
                || result.reward.tag != OE_R_INT || result.reward.as.i != 1
                || !copy_field(terminal, sizeof terminal, result.observation,
                               "input_text")
                || !copy_field(reveal, sizeof reveal, result.observation, "answer")
                || strcmp(text, terminal) != 0 || strcmp(answer, reveal) != 0) {
                fail(s, "a computed answer was not accepted or the terminal reveal drifted");
                return false;
            }
            level_exact++;

            if (!answer_task(s, "FINAL: not-a-mathematical-answer", &result)
                || !result.done || result.reward.tag != OE_R_NULL
                || strcmp(oe_obj_get_str(result.observation, "input_text", ""), terminal)
                       != 0
                || strcmp(oe_obj_get_str(result.observation, "answer", ""), reveal) != 0) {
                fail(s, "the observation did not freeze after done");
                return false;
            }

            obs = reset_task(s, base + i, level);
            if (obs == NULL || !copy_field(again, sizeof again, obs, "input_text")
                || strcmp(text, again) != 0) {
                fail(s, "the same seed and difficulty produced different text");
                return false;
            }
            if (snprintf(near_miss, sizeof near_miss, "%s trailing", answer) < 0
                || !answer_task(s, near_miss, &result)
                || !result.done || result.reward.tag != OE_R_INT) {
                fail(s, "a correct-looking near miss did not receive a verdict");
                return false;
            }
            if (result.reward.as.i != 0) {
                level_wrong++;
            }
        }
        exact += level_exact;
        wrong += level_wrong;
        repeats += level_repeats;
        if (level_repeats * 10 > per) {
            entropy_ok = false;
        }
        printf("%6d  %5ld   %5ld   %14ld   %7ld\n", level, per, level_exact,
               level_wrong, level_repeats);
    }
    printf("\n%ld tasks " DOT " %ld/%ld exact " DOT " %ld wrong answers accepted " DOT
           " %ld repeated prompts within a preset\n",
           per * 3, exact, per * 3, wrong, repeats);
    printf("%ld resets " DOT " %ld steps " DOT " %.2f s\n", s->resets, s->steps,
           now_s() - started);
    if (!entropy_ok) {
        fail(s, "more than one prompt in ten repeated within a preset");
    }
    return exact == per * 3 && wrong == 0 && entropy_ok;
}

static void usage(FILE *out)
{
    int i;

    fprintf(out,
            "usage: mathlab TASK [URL] [--tasks N] [--seed N]\n\n"
            "Independently parses input_text, solves it, checks a wrong answer,\n"
            "repeats the seed, and steps once past done. Tasks:\n");
    for (i = 0; i < FAMILY_COUNT; i++) {
        fprintf(out, "  %-9s %s\n", FAMILIES[i].task, FAMILIES[i].lesson);
    }
}

static const char *arg_value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        return NULL;
    }
    (*i)++;
    return argv[*i];
}

int main(int argc, char **argv)
{
    const family  *f = NULL;
    const char    *url = "http://127.0.0.1:8000";
    int64_t        tasks = MATH_TASKS_DEFAULT;
    int64_t        seed = 7;
    oe_client     *client = NULL;
    const oe_json *meta = NULL;
    session        s;
    oe_err         e;
    int            i;

    memset(&s, 0, sizeof s);
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    for (i = 0; i < FAMILY_COUNT; i++) {
        if (strcmp(argv[1], FAMILIES[i].task) == 0) {
            f = &FAMILIES[i];
        }
    }
    if (f == NULL) {
        if (strcmp(argv[1], "--help") != 0) {
            fprintf(stderr, "mathlab: no task called %s\n", argv[1]);
        }
        usage(strcmp(argv[1], "--help") == 0 ? stdout : stderr);
        return strcmp(argv[1], "--help") == 0 ? 0 : 2;
    }
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--tasks") == 0) {
            if (!parse_i64(arg_value(argc, argv, &i), 3, MATH_TASKS_MAX, &tasks)) {
                fprintf(stderr, "mathlab: --tasks needs 3..%d\n", MATH_TASKS_MAX);
                return 2;
            }
        } else if (strcmp(argv[i], "--seed") == 0) {
            if (!parse_i64(arg_value(argc, argv, &i), 0, INT64_MAX / 2, &seed)) {
                fprintf(stderr, "mathlab: --seed needs a non-negative integer\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "mathlab: unknown flag %s\n", argv[i]);
            return 2;
        } else {
            url = argv[i];
        }
    }
    tasks = (tasks / 3) * 3;
    if (oe_client_url_verdict(url) != OE_URL_OK) {
        fprintf(stderr, "mathlab: URL must be a plain local http:// URL\n");
        return 2;
    }
    e = oe_client_wait_healthy(url, HEALTH_PROBE_MS);
    if (e != OE_OK) {
        fprintf(stderr, "mathlab: waiting for %s " DASH " start %s first\n", url,
                f->task);
        e = oe_client_wait_healthy(url, HEALTH_WAIT_MS);
    }
    if (e != OE_OK || oe_client_open(url, NULL, &client) != OE_OK) {
        fprintf(stderr, "mathlab: could not connect to %s\n", url);
        return 1;
    }
    s.client = client;
    if (oe_client_get(client, "/metadata", &meta) != OE_OK
        || strcmp(oe_obj_get_str(meta, "name", ""), f->env_name) != 0) {
        fprintf(stderr, "mathlab: %s is not %s\n", url, f->env_name);
        oe_client_close(client);
        return 2;
    }

    printf("mathlab %s " DASH " %s\n", f->task, f->lesson);
    printf("server    %s " DASH " %s\n", url, f->env_name);
    printf("run       %ld tasks " DOT " seed %ld " DOT
           " correct, wrong, deterministic, bounded, and frozen-terminal checks\n\n",
           (long) tasks, (long) seed);
    if (!adversarial_preflight(&s, seed)
        || !run_family(&s, f, (long) tasks, seed)) {
        fprintf(stderr, "\nmathlab: stopped after %ld steps: %s\n", s.steps, s.fault);
        oe_client_close(client);
        return 1;
    }
    oe_client_close(client);
    return 0;
}
