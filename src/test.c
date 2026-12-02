#define SZC_TEST
#include "subzeroclaw.c"
#include <assert.h>

static int write_temp(const char *prefix, const char *data, char *out, size_t out_size) {
    snprintf(out, out_size, "/tmp/.szc_%s_XXXXXX", prefix);
    int fd = mkstemp(out); assert(fd >= 0);
    FILE *f = fdopen(fd, "w"); assert(f);
    assert(fputs(data, f) >= 0); assert(fclose(f) == 0);
    return 0;
}

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) printf("  %-40s ", name);
#define PASS() do { printf("✓\n"); tests_passed++; } while(0)
#define FAIL(msg) do { printf("✗ %s\n", msg); tests_failed++; } while(0)

/* ======== TOOL TESTS ======== */

static void test_shell_echo(void) {
    TEST("shell: echo");
    char *r = tool_execute("shell", "{\"command\": \"echo hello_subzeroclaw\"}");
    assert(r);
    if (strstr(r, "hello_subzeroclaw")) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_pipe(void) {
    TEST("shell: pipe + grep");
    char *r = tool_execute("shell", "{\"command\": \"echo abc123def | grep -o '[0-9]\\\\+'\"}");
    assert(r);
    if (strstr(r, "123")) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_stderr(void) {
    TEST("shell: captures stderr");
    char *r = tool_execute("shell", "{\"command\": \"LC_ALL=C ls /nonexistent_path_xyz\"}");
    assert(r);
    if (strstr(r, "No such file") || strstr(r, "cannot access") || strstr(r, "error")) PASS();
    else FAIL(r);
    free(r);
}

static void test_unknown_tool(void) {
    TEST("unknown tool returns error");
    char *r = tool_execute("teleport", "{\"destination\": \"mars\"}");
    assert(r);
    if (strstr(r, "unknown tool")) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_bad_args(void) {
    TEST("shell: bad args JSON");
    char *r = tool_execute("shell", "not json at all");
    assert(r);
    if (strstr(r, "error")) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_heredoc(void) {
    TEST("shell: heredoc not corrupted by wrap");
    char *r = tool_execute("shell",
        "{\"command\": \"cat <<'END'\\nhello_heredoc\\nEND\"}");
    assert(r);
    if (strstr(r, "hello_heredoc")) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_exit_code_ok(void) {
    TEST("shell: exit code prefix on success");
    char *r = tool_execute("shell", "{\"command\": \"true\"}");
    assert(r);
    if (strstr(r, "[exit:0]") == r) PASS();
    else FAIL(r);
    free(r);
}

static void test_shell_exit_code_fail(void) {
    TEST("shell: exit code prefix on failure");
    char *r = tool_execute("shell", "{\"command\": \"exit 42\"}");
    assert(r);
    if (strstr(r, "[exit:42]") == r) PASS();
    else FAIL(r);
    free(r);
}

/* ======== STDIN TURN FRAMING TESTS ======== */

/* A turn is framed by a delimiter, not by escaping its content: '\0' for a
   driving program (pipe/FIFO), '\n' for a human at a tty. read_turn must hand
   back the bytes between delimiters completely verbatim. Regression guard for
   the restart-flood bug where a multi-line preamble fanned out into one LLM
   turn (and one reply) per line. */
static void test_turn_nul_keeps_newlines_one_turn(void) {
    TEST("read_turn: NUL-framed multi-line stays one turn");
    /* one turn carrying real newlines, ended by NUL, then a second turn */
    FILE *f = fmemopen("line1\nline2\nline3\0second", 24, "r");
    char *a = read_turn(f, '\0');
    char *b = read_turn(f, '\0');
    if (a && b && strcmp(a, "line1\nline2\nline3") == 0
              && strcmp(b, "second") == 0) PASS();
    else FAIL(a ? a : "(null)");
    free(a); free(b); if (f) fclose(f);
}

static void test_turn_content_verbatim(void) {
    TEST("read_turn: backslashes passed through verbatim");
    /* "a\nb" as typed (backslash, n) must NOT become a newline */
    FILE *f = fmemopen("a\\nb\0", 5, "r");
    char *r = read_turn(f, '\0');
    if (r && strcmp(r, "a\\nb") == 0) PASS();   /* a, backslash, n, b */
    else FAIL(r ? r : "(null)");
    free(r); if (f) fclose(f);
}

static void test_turn_newline_framed_tty(void) {
    TEST("read_turn: newline-framed turns (tty path)");
    FILE *f = fmemopen("first\nsecond\n", 13, "r");
    char *a = read_turn(f, '\n');
    char *b = read_turn(f, '\n');
    if (a && b && strcmp(a, "first") == 0 && strcmp(b, "second") == 0) PASS();
    else FAIL(a ? a : "(null)");
    free(a); free(b); if (f) fclose(f);
}

static void test_turn_eof_empty_is_null(void) {
    TEST("read_turn: EOF with no bytes returns NULL");
    FILE *f = tmpfile(); assert(f); /* zero-sized fmemopen is not portable */
    char *r = read_turn(f, '\0');
    if (r == NULL) PASS();
    else FAIL(r);
    free(r); if (f) fclose(f);
}

/* ======== JSON / TOOLS DEFINITION TESTS ======== */

static void test_tools_definitions(void) {
    TEST("TOOLS_JSON structure");
    cJSON *tools = cJSON_Parse(TOOLS_JSON);
    assert(tools);
    int n = cJSON_GetArraySize(tools);
    if (n == 1) PASS();
    else { char m[64]; snprintf(m, 64, "expected 1 tool, got %d", n); FAIL(m); }

    /* verify shell tool structure */
    cJSON *t0 = cJSON_GetArrayItem(tools, 0);
    cJSON *fn = cJSON_GetObjectItem(t0, "function");
    cJSON *name = cJSON_GetObjectItem(fn, "name");
    assert(name && strcmp(name->valuestring, "shell") == 0);

    cJSON_Delete(tools);
}

/* ======== RESPONSE PARSING TESTS ======== */

static void test_parse_stop_response(void) {
    TEST("parse_response: stop");
    const char *mock = "{"
        "\"choices\": [{"
        "  \"finish_reason\": \"stop\","
        "  \"message\": {"
        "    \"role\": \"assistant\","
        "    \"content\": \"Hello from the forest!\""
        "  }"
        "}]"
        "}";
    Response resp;
    int rc = parse_response(mock, &resp);
    if (rc == 0 &&
        strcmp(resp.finish_reason, "stop") == 0 &&
        resp.text && strstr(resp.text, "forest") &&
        resp.tool_calls == NULL)
        PASS();
    else
        FAIL("parse mismatch");
    response_free(&resp);
}

static void test_parse_tool_calls_response(void) {
    TEST("parse_response: tool_calls");
    const char *mock = "{"
        "\"choices\": [{"
        "  \"finish_reason\": \"tool_calls\","
        "  \"message\": {"
        "    \"role\": \"assistant\","
        "    \"content\": null,"
        "    \"tool_calls\": [{"
        "      \"id\": \"call_abc123\","
        "      \"type\": \"function\","
        "      \"function\": {"
        "        \"name\": \"shell\","
        "        \"arguments\": \"{\\\"command\\\": \\\"uname -a\\\"}\""
        "      }"
        "    }]"
        "  }"
        "}]"
        "}";
    Response resp;
    int rc = parse_response(mock, &resp);
    int ok = (rc == 0 &&
        strcmp(resp.finish_reason, "tool_calls") == 0 &&
        resp.text == NULL &&
        resp.tool_calls != NULL &&
        cJSON_GetArraySize(resp.tool_calls) == 1);
    if (ok) PASS();
    else FAIL("parse mismatch");
    response_free(&resp);
}

static void test_parse_tool_use_response(void) {
    TEST("parse_response: tool_use alias");
    const char *mock = "{"
        "\"choices\": [{"
        "  \"finish_reason\": \"tool_use\","
        "  \"message\": {"
        "    \"role\": \"assistant\","
        "    \"content\": null,"
        "    \"tool_calls\": [{"
        "      \"id\": \"call_alias\","
        "      \"type\": \"function\","
        "      \"function\": {"
        "        \"name\": \"shell\","
        "        \"arguments\": \"{\\\"command\\\": \\\"echo alias\\\"}\""
        "      }"
        "    }]"
        "  }"
        "}]"
        "}";
    Response resp;
    int rc = parse_response(mock, &resp);
    int ok = (rc == 0 &&
        strcmp(resp.finish_reason, "tool_use") == 0 &&
        response_has_tool_calls(&resp));
    if (ok) PASS();
    else FAIL("tool_use alias was not recognized as a tool-call turn");
    response_free(&resp);
}

static void test_parse_error_response(void) {
    TEST("parse_response: API error");
    const char *mock = "{\"error\": {\"message\": \"rate limited\"}}";
    Response resp;
    int rc = parse_response(mock, &resp);
    if (rc == -1) PASS();
    else { FAIL("expected -1"); response_free(&resp); }
}

static void test_parse_garbage(void) {
    TEST("parse_response: garbage input");
    Response resp;
    int rc = parse_response("not json {{{", &resp);
    if (rc == -1) PASS();
    else { FAIL("expected -1"); response_free(&resp); }
}

/* ======== END-TO-END MOCK TEST ======== */

static void test_full_tool_dispatch(void) {
    TEST("e2e: parse tool_call -> execute -> result");
    const char *mock_args = "{\"command\": \"echo subzeroclaw_e2e_ok\"}";
    char *result = tool_execute("shell", mock_args);
    assert(result);

    cJSON *tool_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(tool_msg, "role", "tool");
    cJSON_AddStringToObject(tool_msg, "tool_call_id", "call_test");
    cJSON_AddStringToObject(tool_msg, "content", result);

    cJSON *role = cJSON_GetObjectItem(tool_msg, "role");
    cJSON *content = cJSON_GetObjectItem(tool_msg, "content");

    if (strcmp(role->valuestring, "tool") == 0 &&
        strstr(content->valuestring, "subzeroclaw_e2e_ok"))
        PASS();
    else
        FAIL("e2e mismatch");

    cJSON_Delete(tool_msg);
    free(result);
}

/* ======== MALFORMED TOOL-CALL TESTS ======== */

/* Build one tool_call object: {"id":..,"function":{"name":"shell","arguments":<args_json>}}.
   `arguments` is the model-supplied JSON string (subzeroclaw cJSON_Parses it). */
static cJSON *mk_tool_call(const char *id, const char *args_json) {
    cJSON *tc = cJSON_CreateObject();
    cJSON_AddStringToObject(tc, "id", id);
    cJSON *fn = cJSON_CreateObject();
    cJSON_AddStringToObject(fn, "name", "shell");
    cJSON_AddStringToObject(fn, "arguments", args_json);
    cJSON_AddItemToObject(tc, "function", fn);
    return tc;
}

static void test_round_has_command(void) {
    TEST("round_has_command: real vs empty tool-call rounds");
    cJSON *valid = cJSON_CreateArray();
    cJSON_AddItemToArray(valid, mk_tool_call("c1", "{\"command\":\"echo hi\"}"));
    cJSON *empty = cJSON_CreateArray();
    cJSON_AddItemToArray(empty, mk_tool_call("c1", ""));                /* arguments "" — the real bug */
    cJSON_AddItemToArray(empty, mk_tool_call("c2", "{}"));             /* no command key */
    cJSON *mixed = cJSON_CreateArray();
    cJSON_AddItemToArray(mixed, mk_tool_call("c1", ""));               /* empty */
    cJSON_AddItemToArray(mixed, mk_tool_call("c2", "{\"command\":\"ls\"}")); /* valid */
    cJSON *blank = cJSON_CreateArray();
    cJSON_AddItemToArray(blank, mk_tool_call("c1", "{\"command\":\"\"}"));   /* blank command string */
    cJSON *none = cJSON_CreateArray();
    int ok =
        round_has_command(valid) == 1 &&
        round_has_command(empty) == 0 &&
        round_has_command(mixed) == 1 &&
        round_has_command(blank) == 0 &&
        round_has_command(none)  == 0;
    if (ok) PASS(); else FAIL("round_has_command mismatch");
    cJSON_Delete(valid); cJSON_Delete(empty); cJSON_Delete(mixed);
    cJSON_Delete(blank); cJSON_Delete(none);
}

/* The kept path's integrity invariant (object §3): a round round_has_command lets
   through (some call carries a command) is RECORDED, so process_tool_calls must
   leave no orphan — every tool_call_id, the empty ones included, gets a matching
   `tool` reply or the next request 400s. Asserted on a MIXED round, exactly the
   shape the discard guard keeps. (round_has_command, the discard gate, is covered
   above; here we pin the complementary record-and-pair half.) */
static void test_recorded_round_pairs_every_call(void) {
    TEST("recorded mixed round: every tool_call_id paired (no orphan)");
    cJSON *tool_calls = cJSON_CreateArray();
    cJSON_AddItemToArray(tool_calls, mk_tool_call("c1", ""));                          /* empty — kept because the round is mixed */
    cJSON_AddItemToArray(tool_calls, mk_tool_call("c2", "{\"command\":\"echo ok\"}")); /* runnable */
    cJSON *msgs = cJSON_CreateArray();
    process_tool_calls(tool_calls, msgs, NULL);

    int n = cJSON_GetArraySize(msgs), seen_c1 = 0, seen_c2 = 0, all_tool = 1;
    for (int i = 0; i < n; i++) {
        cJSON *m = cJSON_GetArrayItem(msgs, i);
        cJSON *role = cJSON_GetObjectItem(m, "role");
        cJSON *tcid = cJSON_GetObjectItem(m, "tool_call_id");
        if (!role || !cJSON_IsString(role) || strcmp(role->valuestring, "tool")) all_tool = 0;
        if (tcid && cJSON_IsString(tcid) && !strcmp(tcid->valuestring, "c1")) seen_c1 = 1;
        if (tcid && cJSON_IsString(tcid) && !strcmp(tcid->valuestring, "c2")) seen_c2 = 1;
    }
    if (n == 2 && all_tool && seen_c1 && seen_c2) PASS();
    else FAIL("orphaned tool_call_id (mixed round not fully paired)");

    cJSON_Delete(tool_calls);
    cJSON_Delete(msgs);
}

/* A command ends the turn by touching $SUBZEROCLAW_END_TURN_FILE, and only when
   it is the round's single call. Output and exit status never do. */
static void test_end_turn_file(void) {
    TEST("end-turn file: one-call round ends, others don't");
    end_turn_init();
    const char *touch = "{\"command\":\"touch \\\"$SUBZEROCLAW_END_TURN_FILE\\\"\"}";
    cJSON *one = cJSON_CreateArray(), *two = cJSON_CreateArray(), *plain = cJSON_CreateArray();
    cJSON *msgs = cJSON_CreateArray();
    cJSON_AddItemToArray(one, mk_tool_call("c1", touch));
    cJSON_AddItemToArray(two, mk_tool_call("c2", touch));
    cJSON_AddItemToArray(two, mk_tool_call("c3", "{\"command\":\"echo unread\"}"));
    cJSON_AddItemToArray(plain, mk_tool_call("c4", "{\"command\":\"echo $SUBZEROCLAW_END_TURN_FILE; exit 111\"}"));
    int ok =
        process_tool_calls(one, msgs, NULL) == 1 &&
        process_tool_calls(two, msgs, NULL) == 0 &&     /* the model must read c3 first */
        access(end_file, F_OK) != 0 &&                  /* ...and the request does not leak on */
        process_tool_calls(plain, msgs, NULL) == 0 &&
        cJSON_GetArraySize(msgs) == 4;
    if (ok) PASS(); else FAIL("end-turn file mismatch");
    rmdir(end_dir);
    cJSON_Delete(one); cJSON_Delete(two); cJSON_Delete(plain); cJSON_Delete(msgs);
}

/* ======== SYSTEM PROMPT / SKILLS TEST ======== */

static void test_system_prompt(void) {
    TEST("system prompt builds without crash");
    char *p = agent_build_system_prompt("/nonexistent_dir");
    assert(p);
    if (strstr(p, "SubZeroClaw")) PASS();
    else FAIL("missing base prompt");
    free(p);
}

static void test_skills_loading(void) {
    TEST("skills: loads .md files into prompt");
    system("mkdir -p /tmp/szc_skills");
    FILE *f = fopen("/tmp/szc_skills/email.md", "w");
    fprintf(f, "You can use himalaya for email.\n");
    fclose(f);

    char *p = agent_build_system_prompt("/tmp/szc_skills");
    assert(p);
    if (strstr(p, "himalaya")) PASS();
    else FAIL("skill not loaded");
    free(p);
    system("rm -rf /tmp/szc_skills");
}

/* ======== REQUEST BUILDING TESTS ======== */

static void test_build_request(void) {
    TEST("build_request: JSON structure + session, no hardcoded model");
    Config cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.session, MAX_VALUE, "sid-123");
    cJSON *msgs = cJSON_CreateArray();
    cJSON_AddItemToArray(msgs, make_msg("system", "hello"));
    cJSON *tools = cJSON_Parse(TOOLS_JSON);
    char *json = build_request(&cfg, msgs, tools);
    assert(json);
    cJSON *req = cJSON_Parse(json);
    assert(req);
    cJSON *session = cJSON_GetObjectItem(req, "session");
    cJSON *model = cJSON_GetObjectItem(req, "model");
    cJSON *m = cJSON_GetObjectItem(req, "messages");
    cJSON *t = cJSON_GetObjectItem(req, "tools");
    if (session && strcmp(session->valuestring, "sid-123") == 0 &&
        !model &&                       /* the agent ships no model; it rides in REQUEST_EXTRA */
        m && cJSON_GetArraySize(m) == 1 &&
        t && cJSON_GetArraySize(t) == 1)
        PASS();
    else
        FAIL("request structure mismatch");
    cJSON_Delete(req); free(json);
    cJSON_Delete(msgs); cJSON_Delete(tools);
}

static void test_build_request_extra_merge(void) {
    TEST("build_request: REQUEST_EXTRA merges, override wins");
    Config cfg; memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.request_extra, MAX_EXTRA,
        "{\"temperature\": 0.5, \"model\": \"override-model\"}");
    cJSON *msgs = cJSON_CreateArray();
    cJSON_AddItemToArray(msgs, make_msg("user", "hi"));
    char *json = build_request(&cfg, msgs, NULL);
    assert(json);
    cJSON *req = cJSON_Parse(json); assert(req);
    cJSON *temp  = cJSON_GetObjectItem(req, "temperature");
    cJSON *model = cJSON_GetObjectItem(req, "model");
    cJSON *m     = cJSON_GetObjectItem(req, "messages");
    int model_keys = 0; cJSON *c = NULL;
    cJSON_ArrayForEach(c, req) if (c->string && !strcmp(c->string, "model")) model_keys++;
    if (temp && cJSON_IsNumber(temp) && temp->valuedouble == 0.5 &&
        model && !strcmp(model->valuestring, "override-model") &&  /* override wins */
        model_keys == 1 &&                                          /* no duplicate */
        m && cJSON_GetArraySize(m) == 1)
        PASS();
    else FAIL("merge/override mismatch");
    cJSON_Delete(req); free(json); cJSON_Delete(msgs);
}

static void test_build_request_extra_empty(void) {
    TEST("build_request: empty REQUEST_EXTRA leaves body unchanged");
    Config cfg; memset(&cfg, 0, sizeof(cfg));
    cJSON *msgs = cJSON_CreateArray();
    char *json = build_request(&cfg, msgs, NULL);
    cJSON *req = cJSON_Parse(json); assert(req);
    if (cJSON_GetArraySize(req) == 1 &&        /* exactly messages (no session, no model) */
        cJSON_GetObjectItem(req, "messages"))
        PASS();
    else FAIL("body changed when unset");
    cJSON_Delete(req); free(json); cJSON_Delete(msgs);
}

static void test_build_request_extra_garbage(void) {
    TEST("build_request: malformed REQUEST_EXTRA ignored");
    Config cfg; memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.request_extra, MAX_EXTRA, "{not valid json");
    cJSON *msgs = cJSON_CreateArray();
    char *json = build_request(&cfg, msgs, NULL);
    cJSON *req = cJSON_Parse(json);            /* request must still be valid */
    if (req && cJSON_GetObjectItem(req, "messages"))
        PASS();
    else FAIL("garbage broke the request");
    if (req) cJSON_Delete(req); free(json); cJSON_Delete(msgs);
}

/* ======== CONFIG TESTS ======== */

static void test_config_no_key(void) {
    TEST("config: fails without API key");
    unsetenv("SUBZEROCLAW_API_KEY");
    unsetenv("SUBZEROCLAW_ENDPOINT");
    Config cfg;
    /* point config at nonexistent file so file parsing is skipped */
    char *old_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    setenv("HOME", "/tmp/szc_no_config", 1);
    int rc = config_load(&cfg);
    if (old_home) { setenv("HOME", old_home, 1); free(old_home); }
    else unsetenv("HOME");
    if (rc == -1) PASS();
    else FAIL("expected failure");
}

static void test_config_defaults(void) {
    TEST("config: loads with env var");
    setenv("SUBZEROCLAW_API_KEY", "sk-test-fake-key", 1);
    Config cfg;
    int rc = config_load(&cfg);
    if (rc == 0 &&
        strcmp(cfg.api_key, "sk-test-fake-key") == 0 &&
        strstr(cfg.endpoint, "openrouter.ai"))
        PASS();
    else
        FAIL("config mismatch");
    unsetenv("SUBZEROCLAW_API_KEY");
}

static void test_config_scrubs_env(void) {
    TEST("config: scrubs provider env after load");
    char *old_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    setenv("HOME", "/tmp/szc_no_config", 1); /* skip any real config file */
    setenv("SUBZEROCLAW_API_KEY", "sk-test-scrub", 1);
    setenv("SUBZEROCLAW_ENDPOINT", "https://test.example/v1/chat", 1);
    setenv("SUBZEROCLAW_REQUEST_EXTRA", "{\"temperature\":0}", 1);
    Config cfg;
    int rc = config_load(&cfg);
    if (old_home) { setenv("HOME", old_home, 1); free(old_home); }
    else unsetenv("HOME");

    /* values survive in cfg, so requests are unaffected... */
    int cfg_ok = rc == 0 &&
        strcmp(cfg.api_key, "sk-test-scrub") == 0 &&
        strcmp(cfg.endpoint, "https://test.example/v1/chat") == 0 &&
        strcmp(cfg.request_extra, "{\"temperature\":0}") == 0;
    /* ...but are gone from the environment the shell tool inherits */
    int env_scrubbed =
        getenv("SUBZEROCLAW_API_KEY") == NULL &&
        getenv("SUBZEROCLAW_ENDPOINT") == NULL &&
        getenv("SUBZEROCLAW_REQUEST_EXTRA") == NULL;

    if (cfg_ok && env_scrubbed) PASS();
    else if (!cfg_ok) FAIL("cfg lost a provider value");
    else FAIL("env not scrubbed after load");
}

/* ======== MAIN ======== */

static void test_parse_compact_flag(void) {
    TEST("parse_response: reads x_router.compact");
    Response r1, r2;
    int ok1 = parse_response(
        "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"role\":\"assistant\",\"content\":\"hi\"}}],"
        "\"x_router\":{\"compact\":true}}", &r1) == 0;
    int ok2 = parse_response(
        "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"role\":\"assistant\",\"content\":\"hi\"}}]}",
        &r2) == 0;
    if (ok1 && ok2 && r1.compact == 1 && r2.compact == 0) PASS();
    else FAIL("compact flag mismatch");
    if (ok1) response_free(&r1);
    if (ok2) response_free(&r2);
}

static void test_compact_splice(void) {
    TEST("compact_splice: append-only seal keeps post-snapshot turns");
    cJSON *msgs = cJSON_CreateArray();
    cJSON_AddItemToArray(msgs, make_msg("system", "sys"));     /* 0 */
    cJSON_AddItemToArray(msgs, make_msg("user", "u0"));        /* 1 */
    cJSON_AddItemToArray(msgs, make_msg("assistant", "a0"));   /* 2 */
    cJSON_AddItemToArray(msgs, make_msg("user", "u1"));        /* 3 */
    cJSON_AddItemToArray(msgs, make_msg("assistant", "a1"));   /* 4  -> snapshot_len = 5 */
    cJSON_AddItemToArray(msgs, make_msg("user", "u2"));        /* 5  arrived while sealing */
    cJSON_AddItemToArray(msgs, make_msg("assistant", "a2"));   /* 6  */
    char path[64];
    write_temp("testcres",
        "{\"messages\":[{\"role\":\"system\",\"content\":\"sys\"},"
        "{\"role\":\"system\",\"content\":\"SEALED\"}],\"compacted\":true}",
        path, sizeof(path));
    compact_splice(msgs, 5, path, NULL);   /* consumes + unlinks path */
    int n = cJSON_GetArraySize(msgs);
    cJSON *m1 = cJSON_GetArrayItem(msgs, 1), *last = cJSON_GetArrayItem(msgs, n - 1);
    cJSON *c1 = m1 ? cJSON_GetObjectItem(m1, "content") : NULL;
    cJSON *cl = last ? cJSON_GetObjectItem(last, "content") : NULL;
    if (n == 4 &&                                       /* sys + SEALED + u2 + a2 */
        c1 && !strcmp(c1->valuestring, "SEALED") &&
        cl && !strcmp(cl->valuestring, "a2"))           /* post-snapshot turns kept */
        PASS();
    else FAIL("splice result wrong");
    cJSON_Delete(msgs);
}

static void test_decision_contract(void) {
    TEST("decision: typed choices cannot become commands");
    cJSON *criteria = cJSON_Parse("{\"generate\":\"New work\",\"action_0\":\"Read\"}");
    cJSON *reply = cJSON_Parse("{\"answers\":{\"next\":{\"type\":\"choice\",\"choice\":\"action_0\",\"probabilities\":{\"generate\":0.1,\"action_0\":0.9}}}}");
    assert(dm_choice(reply, "next", criteria));
    cJSON *ans = cJSON_GetObjectItem(cJSON_GetObjectItem(reply, "answers"), "next");
    cJSON_ReplaceItemInObject(ans, "choice", cJSON_CreateString("rm -rf anything"));
    assert(!dm_choice(reply, "next", criteria));
    cJSON_Delete(reply); cJSON_Delete(criteria); PASS();
}

static void test_decision_dependencies(void) {
    TEST("decision: dependencies and verification block completion");
    cJSON *a = cJSON_Parse("[{\"description\":\"Edit\",\"command\":\"true\"},{\"description\":\"Check\",\"command\":\"true\",\"after\":[0],\"verify\":true}]");
    int status[DM_ACTIONS] = {0};
    assert(dm_valid_actions(a));
    assert(dm_ready(a, 0, status) && !dm_ready(a, 1, status));
    assert(!dm_can_finish(a, status, "Done"));
    status[0] = -1; assert(!dm_ready(a, 1, status));
    status[0] = 1; assert(dm_ready(a, 1, status));
    status[1] = 1; assert(dm_can_finish(a, status, "Done"));
    cJSON_Delete(a);
    a = cJSON_Parse("[null]"); assert(!dm_valid_actions(a)); cJSON_Delete(a);
    a = cJSON_Parse("[{\"description\":\"Cycle\",\"command\":\"true\",\"after\":[0]}]");
    assert(!dm_valid_actions(a)); cJSON_Delete(a); PASS();
}

static void test_retained_procedures(void) {
    TEST("decision: retain, replace and forget named procedures");
    cJSON *a = cJSON_Parse("[{\"procedure\":\"read\",\"repeat\":true,\"description\":\"Read\",\"command\":\"cat old\"}]");
    cJSON *empty = cJSON_CreateArray();
    int status[DM_ACTIONS] = {-1};
    assert(dm_install(&a, status, empty, NULL));
    assert(cJSON_GetArraySize(a) == 1 && status[0] == -1 && !dm_ready(a, 0, status));
    cJSON *update = cJSON_Parse("[{\"procedure\":\"read\",\"repeat\":true,\"description\":\"Read\",\"command\":\"cat new\"}]");
    assert(dm_install(&a, status, update, NULL));
    assert(cJSON_GetArraySize(a) == 1 && dm_ready(a, 0, status));
    assert(!strcmp(dm_string(cJSON_GetArrayItem(a, 0), "command"), "cat new"));
    cJSON *forget = cJSON_Parse("[\"read\"]");
    assert(!dm_install(&a, status, update, forget)); /* cannot forget and replace together */
    assert(dm_install(&a, status, empty, forget) && !cJSON_GetArraySize(a));
    cJSON_Delete(a); cJSON_Delete(empty); cJSON_Delete(update); cJSON_Delete(forget); PASS();
}

static void test_retained_procedure_bounds(void) {
    TEST("decision: rejected procedure merge preserves previous agenda");
    cJSON *a = cJSON_Parse("[{\"procedure\":\"read\",\"repeat\":true,\"description\":\"Read\",\"command\":\"true\"}]");
    cJSON *full = cJSON_CreateArray(), *before = a;
    for (int i = 0; i < DM_ACTIONS; i++)
        cJSON_AddItemToArray(full, cJSON_Parse("{\"description\":\"Step\",\"command\":\"true\"}"));
    int status[DM_ACTIONS] = {1};
    assert(!dm_install(&a, status, full, NULL) && a == before && status[0] == 1);
    cJSON *invalid = cJSON_Duplicate(a, 1);
    cJSON_AddItemToArray(invalid, cJSON_Duplicate(cJSON_GetArrayItem(a, 0), 1));
    assert(!dm_valid_actions(invalid));
    cJSON_DeleteItemFromArray(invalid, 1);
    cJSON_AddItemToObject(cJSON_GetArrayItem(invalid, 0), "after", cJSON_Parse("[0]"));
    assert(!dm_valid_actions(invalid));
    cJSON_Delete(a); cJSON_Delete(full); cJSON_Delete(invalid); PASS();
}

static void test_decision_wire_admission(void) {
    TEST("decision: ASCII wire size and atomic future-branch admission");
    assert(dm_wire_size("{\"x\":\"é😀\"}") == 27);
    assert(dm_wire_size("{\"x\":\"\x7f\"}") == 15);
    assert(dm_wire_size("\xc0\x80") == (size_t)-1);
    Config cfg = {0}; strcpy(cfg.decision_extra, "{\"policy_ir\":[\"fixture\"]}");
    cJSON *messages = cJSON_CreateArray();
    cJSON_AddItemToArray(messages, make_msg("user", "Preserve task"));
    cJSON *actions = cJSON_Parse("[{\"description\":\"Retain\",\"command\":\"true\",\"repeat\":true,\"procedure\":\"read\"}]");
    int status[DM_ACTIONS] = {1};
    cJSON *proposed = cJSON_Parse("[{\"description\":\"Prepare\",\"command\":\"true\"},{\"description\":\"Later\",\"command\":\"true\",\"after\":[0],\"parameters\":[{\"description\":\"path\",\"values\":[]}]}]");
    cJSON *values = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(proposed, 1), "parameters"), 0), "values");
    char big[1501]; memset(big, 'x', 1500); big[1500] = 0;
    for (int i = 0; i < 25; i++) cJSON_AddItemToArray(values, cJSON_CreateString(big));
    assert(dm_valid_actions(proposed));
    cJSON *before = actions;
    assert(!dm_install_checked(&cfg, messages, "/archive", NULL, &actions, status, proposed, NULL));
    assert(actions == before && status[0] == 1 && cJSON_GetArraySize(actions) == 1);
    cJSON_Delete(proposed); cJSON_Delete(actions); cJSON_Delete(messages); PASS();
}

int main(void) {
    test_decision_wire_admission();
    printf("\n  SubZeroClaw test suite\n");
    printf("  ═══════════════════════════════════════════\n\n");

    test_decision_contract();
    test_decision_dependencies();
    test_retained_procedures();
    test_retained_procedure_bounds();
    test_shell_echo();
    test_shell_pipe();
    test_shell_stderr();
    test_unknown_tool();
    test_shell_bad_args();
    test_shell_heredoc();
    test_shell_exit_code_ok();
    test_shell_exit_code_fail();
    test_turn_nul_keeps_newlines_one_turn();
    test_turn_content_verbatim();
    test_turn_newline_framed_tty();
    test_turn_eof_empty_is_null();
    test_tools_definitions();
    test_parse_stop_response();
    test_parse_tool_calls_response();
    test_parse_tool_use_response();
    test_parse_error_response();
    test_parse_garbage();
    test_build_request();
    test_build_request_extra_merge();
    test_build_request_extra_empty();
    test_build_request_extra_garbage();
    test_parse_compact_flag();
    test_compact_splice();
    test_full_tool_dispatch();
    test_round_has_command();
    test_recorded_round_pairs_every_call();
    test_end_turn_file();
    test_system_prompt();
    test_skills_loading();
    test_config_no_key();
    test_config_defaults();
    test_config_scrubs_env();

    printf("\n  ═══════════════════════════════════════════\n");
    printf("  %d passed, %d failed\n\n", tests_passed, tests_failed);

    return tests_failed > 0 ? 1 : 0;
}
