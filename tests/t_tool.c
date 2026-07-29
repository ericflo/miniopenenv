/* t_tool.c — a tool's answer, which is one JSON value and one failure channel.
 *
 * THE SUBJECT IS src/proto/tool.c: section 9 of <openenv/openenv.h> minus the
 * doors. Nothing here opens a socket or dispatches a method — the two files
 * that do are tested next door, and the three-key ROW this file also owns is
 * asserted there too, because a row is only interesting inside the envelope
 * that carries it. What is checked here is the contract an environment author
 * is handed and the two properties it rests on: a setter either produces a
 * complete value or changes nothing, and a handler needs no error branch to be
 * correct — plus the table lookup, whose empty-name rule is what makes a
 * peer's non-string tool name safe.
 *
 * THE ORACLE FOR THE FIVE STRINGS is OpenEnv's own `mcp_types.py:198-205`, a
 * five-member `str, Enum`. One of the five has been seen on a wire — corpus
 * case 74's last frame carries `"error_type":"tool_not_found"` — and the other
 * four are declared upstream and have never been observed, which is why this
 * file states where they come from rather than where they were captured.
 *
 * THE BYTES ARE COMPARED THROUGH oe_json_write, the same writer the encoders
 * use, because "the result is JSON null" and "the result is the string
 * `null`" are different claims and only one of them is the protocol's. */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/tool.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/str.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));

    T_TRUE(a != NULL);
    return a;
}

/* The result, as the bytes a peer would receive. */
static oe_str result_bytes(oe_arena *a, const oe_tool_out *out)
{
    oe_buf *b = oe_buf_new(a);

    T_EQ_INT(oe_json_write(out->result, b), OE_OK);
    return oe_buf_str(b);
}

#define T_RESULT_IS(a, out, want)                                              \
    do {                                                                       \
        oe_str oe_t_s_ = result_bytes((a), (out));                             \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* =============================================================================
 * 1. The five words
 * ========================================================================== */

static void the_five_error_types_are_the_references_five(void)
{
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_EXECUTION), "execution_error");
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_INVALID_ARGS), "invalid_args");
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_TRANSPORT), "transport_error");
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_NOT_FOUND), "tool_not_found");
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_TIMEOUT), "timeout");

    /* Not a sixth string: the absence of the whole ToolError object. */
    T_EQ_STR(oe_toolerr_name(OE_TOOLERR_NONE), "");

    /* And a value from outside the enum still gets a string back, because the
     * code that reports a failure must not be able to cause one. */
    T_EQ_STR(oe_toolerr_name((oe_toolerr) 99), "");
}

/* =============================================================================
 * 2. What a handler is handed
 * ========================================================================== */

/* Zeroed, with the door recorded and the result already a JSON null — so a
 * handler that sets nothing at all has still answered, and the answer is the
 * one the reference gives for a tool that returns None. */
static void a_handler_is_handed_a_null_result_and_a_door(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;

    T_TRUE(oe__tool_out_init(&out, a, true));
    T_TRUE(out.stepwise);
    T_EQ_INT(out.reward.tag, OE_R_NULL);
    T_TRUE(!out.done);
    T_EQ_INT(out.error, OE_TOOLERR_NONE);
    T_TRUE(out.message == NULL);
    T_TRUE(out.result != NULL);
    T_EQ_INT(oe_kind_of(out.result), OE_NULL);
    T_RESULT_IS(a, &out, "null");

    /* The bool is the dual API boundary and it is the caller's to state: this
     * file cannot tell which door it is on and neither can the handler, which
     * is the whole reason it is a member. */
    T_TRUE(oe__tool_out_init(&out, a, false));
    T_TRUE(!out.stepwise);
    oe_arena_free(a);
}

/* =============================================================================
 * 3. The seven result setters (oe_tool_fail is section 5 — it writes no result)
 * ========================================================================== */

static void every_setter_writes_the_value_it_says(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;
    oe_json    *o;
    oe_json    *arr;

    T_TRUE(oe__tool_out_init(&out, a, false));
    oe_tool_bool(&out, true);
    T_RESULT_IS(a, &out, "true");

    oe_tool_int(&out, -7);
    T_RESULT_IS(a, &out, "-7");

    /* The int/real distinction survives, here as everywhere else: `3` and
     * `3.0` are two documents and a peer can tell them apart. */
    oe_tool_real(&out, 3.0);
    T_RESULT_IS(a, &out, "3.0");

    oe_tool_str(&out, "Hello!");
    T_RESULT_IS(a, &out, "\"Hello!\"");

    oe_tool_null(&out);
    T_RESULT_IS(a, &out, "null");

    /* A container comes back empty and remembers its arena, so the author
     * fills it with section 3's setters and never names one. */
    o = oe_tool_obj(&out);
    oe_obj_set_str(o, "echoed", "Hi");
    oe_obj_set_int(o, "length", 2);
    T_RESULT_IS(a, &out, "{\"echoed\":\"Hi\",\"length\":2}");

    arr = oe_tool_arr(&out);
    oe_arr_add_int(arr, 1);
    oe_arr_add_str(arr, "two");
    T_RESULT_IS(a, &out, "[1,\"two\"]");
    oe_arena_free(a);
}

/* Each call REPLACES the whole value. A handler that changes its mind ends with
 * the second answer and never with half of each. */
static void the_last_setter_wins_whole(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;
    oe_json    *o;

    T_TRUE(oe__tool_out_init(&out, a, false));
    o = oe_tool_obj(&out);
    oe_obj_set_int(o, "half", 1);
    oe_tool_str(&out, "no, this");
    T_RESULT_IS(a, &out, "\"no, this\"");

    /* And the object that was abandoned is still a valid object — it was
     * dropped, not corrupted, which is what makes writing into a stale handle
     * a mistake with no consequences beyond being ignored. */
    oe_obj_set_int(o, "later", 2);
    T_RESULT_IS(a, &out, "\"no, this\"");
    oe_arena_free(a);
}

/* oe_tool_str COPIES, so a buffer on the handler's stack is legal: the host
 * reads the result after the handler has returned. */
static void a_string_result_is_copied_out_of_the_callers_buffer(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;
    char        scratch[8];

    memcpy(scratch, "Hello!", 7);
    T_TRUE(oe__tool_out_init(&out, a, false));
    oe_tool_str(&out, scratch);
    memcpy(scratch, "GONE!!", 7);
    T_RESULT_IS(a, &out, "\"Hello!\"");

    /* NULL is an empty string and not a crash, exactly as oe_obj_set_str
     * treats one: a missing value is a fact about the call, not an exception. */
    oe_tool_str(&out, NULL);
    T_RESULT_IS(a, &out, "\"\"");
    oe_arena_free(a);
}

/* =============================================================================
 * 4. The failure channel
 * ========================================================================== */

static void a_failure_carries_a_code_and_a_copied_sentence(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;
    char        scratch[32];

    memcpy(scratch, "Unknown tool: 'nope'", 21);
    T_TRUE(oe__tool_out_init(&out, a, false));
    oe_tool_fail(&out, OE_TOOLERR_NOT_FOUND, scratch);
    memcpy(scratch, "OVERWRITTEN", 12);

    T_EQ_INT(out.error, OE_TOOLERR_NOT_FOUND);
    T_EQ_STR(out.message, "Unknown tool: 'nope'");
    T_EQ_STR(oe_toolerr_name(out.error), "tool_not_found");

    /* THE ERROR WINS AND THE RESULT IS LEFT ALONE. A handler that reports a
     * failure has reported one whatever else it wrote; the host reads the code
     * first and never reaches the value. */
    oe_tool_str(&out, "a value, written afterwards");
    T_EQ_INT(out.error, OE_TOOLERR_NOT_FOUND);
    T_RESULT_IS(a, &out, "\"a value, written afterwards\"");

    /* Taking it back is spelled the one way it could be spelled. */
    oe_tool_fail(&out, OE_TOOLERR_NONE, NULL);
    T_EQ_INT(out.error, OE_TOOLERR_NONE);
    T_TRUE(out.message == NULL);
    T_RESULT_IS(a, &out, "\"a value, written afterwards\"");

    /* An empty sentence is a sentence: it is not the same fact as no message
     * at all, and the two are distinguishable here because the copy is. */
    oe_tool_fail(&out, OE_TOOLERR_EXECUTION, "");
    T_TRUE(out.message != NULL);
    T_EQ_STR(out.message, "");
    oe_arena_free(a);
}

/* =============================================================================
 * 5. Nothing here can fail from an author's point of view
 * ========================================================================== */

/* A struct nobody prepared: every setter writes nothing, every container comes
 * back NULL, and section 3's setters tolerate that — so the failure mode of a
 * host bug is a null result, never a crash in an author's handler. */
static void every_setter_is_safe_on_an_unprepared_envelope(void)
{
    oe_tool_out out;

    memset(&out, 0, sizeof out);
    oe_tool_null(&out);
    oe_tool_bool(&out, true);
    oe_tool_int(&out, 1);
    oe_tool_real(&out, 1.5);
    oe_tool_str(&out, "x");
    T_TRUE(oe_tool_obj(&out) == NULL);
    T_TRUE(oe_tool_arr(&out) == NULL);
    T_TRUE(out.result == NULL);

    oe_obj_set_str(oe_tool_obj(&out), "k", "v"); /* NULL container: a no-op */

    /* The code survives even when the sentence cannot be copied, which is the
     * right half to keep: a client branches on the code. */
    oe_tool_fail(&out, OE_TOOLERR_EXECUTION, "no arena to copy into");
    T_EQ_INT(out.error, OE_TOOLERR_EXECUTION);
    T_TRUE(out.message == NULL);

    /* And a NULL envelope is every one of them doing nothing at all. */
    oe_tool_null(NULL);
    oe_tool_bool(NULL, true);
    oe_tool_int(NULL, 1);
    oe_tool_real(NULL, 1.5);
    oe_tool_str(NULL, "x");
    T_TRUE(oe_tool_obj(NULL) == NULL);
    T_TRUE(oe_tool_arr(NULL) == NULL);
    oe_tool_fail(NULL, OE_TOOLERR_EXECUTION, "x");
}

/* An arena with nothing left: the initialiser says so, and the setters stay
 * safe. The reply for this message is going to be an error frame — the
 * exhausted arena becomes one at the encode boundary — which is why a handler
 * still needs no branch. */
static void an_exhausted_arena_is_reported_once_and_never_crashes(void)
{
    /* A small budget, spent before the tool call starts. The loop is bounded
     * because a test that can hang is a test that will: a chunk is clamped to
     * whatever budget is left, so the arena latches within a few nodes. */
    oe_arena   *a = oe_arena_new(0, 512);
    oe_tool_out out;
    int         i;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    for (i = 0; i < 1000 && oe_arena_ok(a); i++) {
        (void) oe_json_obj(a);
    }
    T_TRUE(!oe_arena_ok(a));

    T_TRUE(!oe__tool_out_init(&out, a, true));
    T_TRUE(out.result == NULL);
    T_TRUE(out.stepwise); /* what the caller said is recorded either way */

    oe_tool_str(&out, "nowhere to put this");
    T_TRUE(out.result == NULL);
    oe_arena_free(a);

    T_TRUE(!oe__tool_out_init(NULL, NULL, false));
}

/* THE LOOKUP, AND THE ONE ROW OF IT THAT IS A SAFETY PROPERTY. A tool table
 * ends at OE_TOOLS_END — a row whose `name` is NULL — so no row can be named
 * "", and an empty name is therefore guaranteed to find nothing. That matters
 * because it is where a peer's non-string `name` lands: `{"name":5}` passes the
 * agent door's Python truth test, `oe_json_str` hands the caller an empty slice
 * rather than failing, and the lookup has to be the thing that says no. */
static void the_lookup_is_exact_and_an_empty_name_finds_nothing(void)
{
    static const oe_tool TOOLS[] = {
        { "bump", "Double the amount.", NULL, NULL, NULL },
        { "cat", NULL, NULL, NULL, NULL },
        OE_TOOLS_END
    };

    T_TRUE(oe__tool_find(TOOLS, OE_STR("bump")) == &TOOLS[0]);
    T_TRUE(oe__tool_find(TOOLS, OE_STR("cat")) == &TOOLS[1]);

    /* Exact bytes, like every other name comparison in this program: the
     * reference compares Python strings, which fold nothing and trim nothing. */
    T_TRUE(oe__tool_find(TOOLS, OE_STR("Bump")) == NULL);
    T_TRUE(oe__tool_find(TOOLS, OE_STR("bump ")) == NULL);
    T_TRUE(oe__tool_find(TOOLS, OE_STR("bum")) == NULL);
    T_TRUE(oe__tool_find(TOOLS, OE_STR("nope")) == NULL);

    /* The two that are not about spelling. */
    T_TRUE(oe__tool_find(TOOLS, oe_str_empty()) == NULL);
    T_TRUE(oe__tool_find(NULL, OE_STR("bump")) == NULL);
}

/* GAP-21's KEY SET, the gate the agent door reproduces in src/server/mcp.c. A
 * key is declared when the tool's PUBLISHED schema names it as a property — from
 * `args_schema_json` when a tool leans on the escape hatch (srvonly's `bump`),
 * from the `args` field table when it does not, and from nothing at all for a
 * tool that publishes `{}` (srvonly's `cat`). Membership is the whole test; a
 * key's TYPE is never consulted, which is the KEY-SET-ONLY half of GAP-21. */
static void an_undeclared_argument_is_seen_key_set_only(void)
{
    static const oe_field FIELD_ARGS[] = {
        { "amount", OE_F_INT, "1", NULL },
        OE_FIELDS_END
    };
    static const oe_tool TOOLS[] = {
        /* `amount` declared through a literal schema, as srvonly's bump does. */
        { "literal", "d", NULL,
          "{\"properties\":{\"amount\":{\"type\":\"integer\"}},"
          "\"type\":\"object\"}", NULL },
        /* the same key declared through a field table instead. */
        { "table", "d", FIELD_ARGS, NULL, NULL },
        /* neither: publishes `{}`, so every key is undeclared. */
        { "none", NULL, NULL, NULL, NULL },
        OE_TOOLS_END
    };
    oe_arena *a  = arena_new();
    oe_err    st = OE_OK;

#define ARGS(s) oe_json_parse(a, (s), strlen(s), &st)

    /* Declared passes; undeclared trips; a mix trips on the undeclared member.
     * The literal-schema tool and the field-table tool agree — both name
     * `amount` — which is the point: one declared set, two ways to spell it. */
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[0], ARGS("{\"amount\":7}"), a));
    T_TRUE(oe__tool_arg_undeclared(&TOOLS[0], ARGS("{\"nope\":1}"), a));
    T_TRUE(oe__tool_arg_undeclared(&TOOLS[0],
                                   ARGS("{\"amount\":7,\"nope\":1}"), a));
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[1], ARGS("{\"amount\":7}"), a));
    T_TRUE(oe__tool_arg_undeclared(&TOOLS[1], ARGS("{\"nope\":1}"), a));

    /* TYPE is never consulted: a string where the schema says integer is a
     * DECLARED key and passes, which is the divergence GAP-21 keeps. */
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[0], ARGS("{\"amount\":\"seven\"}"),
                                    a));

    /* A tool that declares nothing refuses every key and accepts the empty
     * object — `**{}` for a no-argument function. */
    T_TRUE(oe__tool_arg_undeclared(&TOOLS[2], ARGS("{\"x\":1}"), a));
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[2], ARGS("{}"), a));
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[0], ARGS("{}"), a));

    /* A non-object `arguments` is the caller's to refuse (the non-mapping
     * -32603), so this KEY-SET check answers false rather than double-refusing;
     * a NULL tool is a caller bug and answers false too. */
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[0], ARGS("[1]"), a));
    T_TRUE(!oe__tool_arg_undeclared(&TOOLS[0], ARGS("null"), a));
    T_TRUE(!oe__tool_arg_undeclared(NULL, ARGS("{\"x\":1}"), a));

#undef ARGS
    T_EQ_INT(st, OE_OK); /* every ARGS above parsed */
    oe_arena_free(a);
}

/* =============================================================================
 * 6. The sentence a missing row owes
 *
 * ORACLE: corpus case 74 frame 4, `"message":"Unknown tool: 'nope'"`, which is
 * FastMCP's `f"Unknown tool: {name!r}"` — an f-string with `!r`, so Python's
 * repr with its quoting rules and not the bare `str()` the agent door's "Tool
 * not found: <name>" uses. Two doors, two sentences, both the reference's.
 * ========================================================================== */

static void the_unknown_tool_sentence_is_pythons_repr(void)
{
    oe_tool_msg m;

    /* The captured byte, exactly. */
    T_EQ_STR(oe__tool_unknown_message(&m, OE_STR("nope")),
             "Unknown tool: 'nope'");

    /* THE QUOTING RULE A C SERVER WOULD OTHERWISE GET WRONG: CPython switches
     * to double quotes rather than escaping an apostrophe, so a tool named
     * `it's` is spelled one way and a tool named `say "hi"` the other. Nothing
     * in the corpus has either — this is pyrepr.c's rule, reached through a
     * second caller, and it is the reason the sentence is composed in
     * src/proto/ rather than in each host. */
    T_EQ_STR(oe__tool_unknown_message(&m, OE_STR("it's")),
             "Unknown tool: \"it's\"");
    T_EQ_STR(oe__tool_unknown_message(&m, OE_STR("say \"hi\"")),
             "Unknown tool: 'say \"hi\"'");
    T_EQ_STR(oe__tool_unknown_message(&m, OE_STR("tab\there")),
             "Unknown tool: 'tab\\there'");

    /* An empty or absent name is a name nobody declared, and it gets the same
     * sentence with two quotes in it — the lookup already refused it
     * (oe__tool_find), so this is only how that refusal reads. */
    T_EQ_STR(oe__tool_unknown_message(&m, oe_str_empty()), "Unknown tool: ''");

    /* SAFETY: the name is the PEER'S bytes coming back inside our sentence, so
     * it meets the cap and the marker every reflection site in this program
     * meets (errors.h section 4a). Sixty-four bytes of repr survive — two of
     * them the quotes — and the marker says the rest did not. */
    {
        const char *got = oe__tool_unknown_message(
            &m, OE_STR("0123456789012345678901234567890123456789"
                       "0123456789012345678901234567890123456789"));
        oe_str      s   = oe_str_cstr(got);

        T_EQ_INT((int) s.n, (int) (sizeof "Unknown tool: " - 1) + 64 + 3);
        T_EQ_MEM(s.p, 17, "Unknown tool: '01", 17);
        T_EQ_MEM(s.p + s.n - 3, 3, "...", 3);
    }

    /* And the reporter of a failure must not be the thing that fails. */
    T_EQ_STR(oe__tool_unknown_message(NULL, OE_STR("nope")), "");
}

int main(void)
{
    T_RUN(the_five_error_types_are_the_references_five);
    T_RUN(a_handler_is_handed_a_null_result_and_a_door);
    T_RUN(every_setter_writes_the_value_it_says);
    T_RUN(the_last_setter_wins_whole);
    T_RUN(a_string_result_is_copied_out_of_the_callers_buffer);
    T_RUN(a_failure_carries_a_code_and_a_copied_sentence);
    T_RUN(every_setter_is_safe_on_an_unprepared_envelope);
    T_RUN(an_exhausted_arena_is_reported_once_and_never_crashes);
    T_RUN(the_lookup_is_exact_and_an_empty_name_finds_nothing);
    T_RUN(an_undeclared_argument_is_seen_key_set_only);
    T_RUN(the_unknown_tool_sentence_is_pythons_repr);
    return T_SUMMARY("t_tool");
}
