#include "terminator.h"
#include <assert.h>

static int g_tests_passed = 0;
static int g_tests_failed = 0;

#define TEST_ASSERT(cond, msg) do { \
    if (cond) { \
        printf("  [PASS] %s\n", msg); \
        g_tests_passed++; \
    } else { \
        printf("  [FAIL] %s (line %d)\n", msg, __LINE__); \
        g_tests_failed++; \
    } \
} while(0)

void test_history_search(void) {
    printf("Testing Task 9: Searchable History & LCS algorithm...\n");
    history_init(EXEC_MODE_THREAD);

    history_add("ls -la");
    history_add("gcc -o myprog myprog.c");
    history_add("./myprog < in.txt");
    history_add("echo 'hello world'");

    /* Exact match */
    char res[10][HIST_MAX_CMD_LEN];
    int count = history_search("ls -la", res, 10);
    TEST_ASSERT(count == 1 && strcmp(res[0], "ls -la") == 0, "Exact match for 'ls -la'");

    /* Longest Common Substring match for 'myprog' */
    count = history_search("myprog", res, 10);
    TEST_ASSERT(count >= 2, "LCS matches for 'myprog' found at least 2 entries");
    bool found_gcc = false, found_run = false;
    for (int i = 0; i < count; i++) {
        if (strstr(res[i], "gcc -o myprog myprog.c")) found_gcc = true;
        if (strstr(res[i], "./myprog < in.txt")) found_run = true;
    }
    TEST_ASSERT(found_gcc && found_run, "Both commands sharing 'myprog' returned");

    /* No match (< 3 chars or nonexistent) */
    count = history_search("xyz", res, 10);
    TEST_ASSERT(count == 0, "No match for 'xyz' returns 0");

    count = history_search("ab", res, 10);
    TEST_ASSERT(count == 0, "Search term <= 2 chars returns 0 matches");

    history_cleanup();
}

void test_autocomplete(void) {
    printf("Testing Task 10: Autocomplete (LCP & Numbered Picker)...\n");

    /* Create scratch test files */
    system("mkdir -p /tmp/terminator_test_dir && touch /tmp/terminator_test_dir/abc.txt /tmp/terminator_test_dir/abcd.txt /tmp/terminator_test_dir/def.txt");

    AutocompleteState ac;
    autocomplete_init(&ac);

    /* Single match */
    char line1[MAX_LINE_LEN] = "./myprog de";
    int cur1 = strlen(line1);
    char hint[512] = {0};
    bool res1 = autocomplete_trigger(&ac, "/tmp/terminator_test_dir", line1, &cur1, hint, sizeof(hint));
    TEST_ASSERT(res1 && strcmp(line1, "./myprog def.txt ") == 0, "Single match 'de' completes to 'def.txt '");

    /* Ambiguous match -> LCP then numbered list */
    char line2[MAX_LINE_LEN] = "./myprog ab";
    int cur2 = strlen(line2);
    autocomplete_reset(&ac);
    bool res2 = autocomplete_trigger(&ac, "/tmp/terminator_test_dir", line2, &cur2, hint, sizeof(hint));
    TEST_ASSERT(res2, "Multiple matches triggered");
    TEST_ASSERT(ac.match_count == 2, "Found 2 matches for 'ab'");
    TEST_ASSERT(strstr(hint, "1. abc.txt") != NULL && strstr(hint, "2. abcd.txt") != NULL, "Numbered list generated in hint");

    /* Pick option 1 */
    bool pick_res = autocomplete_handle_key(&ac, '1', line2, &cur2);
    TEST_ASSERT(pick_res && strstr(line2, "abc.txt ") != NULL, "Pressing '1' picked abc.txt");

    system("rm -rf /tmp/terminator_test_dir");
}

void test_script_interpreter(void) {
    printf("Testing Task 11: Bash Script Interpreter...\n");

    /* Test syntax checker */
    char valid_script[] = "if [ -f \"file\" ]; then\necho ok\nelse\necho no\nfi\n";
    char err[256];
    bool valid = script_check_syntax(valid_script, err, sizeof(err));
    TEST_ASSERT(valid, "Valid if-then-else-fi passes syntax check");

    char invalid_script[] = "if [ -f \"file\" ]; then\necho ok\n# missing fi\n";
    bool invalid = script_check_syntax(invalid_script, err, sizeof(err));
    TEST_ASSERT(!invalid, "Missing fi detected as syntax error");

    /* Test script execution */
    int out_p[2];
    pipe(out_p);
    char *argv[] = { "arg1", NULL };
    int ret = script_execute_file("tests/test_script.sh", 1, argv, out_p[1], ".", NULL);
    close(out_p[1]);

    char buf[1024];
    ssize_t n = read(out_p[0], buf, sizeof(buf) - 1);
    close(out_p[0]);
    if (n > 0) buf[n] = '\0'; else buf[0] = '\0';

    TEST_ASSERT(ret == 0, "test_script.sh executed successfully with status 0");
    TEST_ASSERT(strstr(buf, "One argument: arg1") != NULL, "Script expanded $1 correctly");
    TEST_ASSERT(strstr(buf, "Status is ready") != NULL, "String condition evaluated correctly");
    TEST_ASSERT(strstr(buf, "Value is between 10 and 50") != NULL, "Nested if condition evaluated correctly");
}

void test_quoting_and_substitutions(void) {
    printf("Testing Task 3: Quoting and Command Substitutions...\n");

    /* Multiline incompleteness detection */
    TEST_ASSERT(shell_is_line_incomplete("echo \"hello"), "Unclosed double quote is incomplete");
    TEST_ASSERT(shell_is_line_incomplete("echo 'hello"), "Unclosed single quote is incomplete");
    TEST_ASSERT(shell_is_line_incomplete("echo $(pwd"), "Unclosed $( is incomplete");
    TEST_ASSERT(shell_is_line_incomplete("echo line continuation\\"), "Trailing backslash is incomplete");
    TEST_ASSERT(!shell_is_line_incomplete("echo \"hello\""), "Closed quotes are complete");

    /* Quoting rules */
    char out[MAX_CMD_LEN];
    shell_expand_substitutions_and_vars("echo 'literal: $HOME' \"expanded: $HOME\"", out, sizeof(out), ".", 0);
    TEST_ASSERT(strstr(out, "'literal: $HOME'") != NULL, "Single quote preserved literal $HOME");
    TEST_ASSERT(strstr(out, getenv("HOME")) != NULL, "Double quote expanded $HOME");

    /* Command substitution */
    shell_expand_substitutions_and_vars("echo $(basename $(pwd))", out, sizeof(out), ".", 0);
    TEST_ASSERT(strstr(out, "Terminator") != NULL, "Nested $(basename $(pwd)) evaluated to Terminator");
}

void test_config_hotkeys(void) {
    printf("Testing Task 7: Hotkey configuration and conflict detection...\n");

    config_init(NULL);

    /* Lookup default */
    KeyAction a_home = config_lookup(XK_a, ControlMask);
    TEST_ASSERT(a_home == ACTION_MOVE_HOME, "Default Ctrl+A binds to MOVE_HOME");

    /* Rebind action */
    char err[128];
    bool rebind_ok = config_set_binding("MOVE_HOME", "Ctrl+H", err, sizeof(err));
    TEST_ASSERT(rebind_ok, "Rebinding MOVE_HOME to Ctrl+H succeeded");
    KeyAction a_new = config_lookup(XK_h, ControlMask);
    TEST_ASSERT(a_new == ACTION_MOVE_HOME, "Ctrl+H now maps to MOVE_HOME");

    /* Conflict detection */
    bool conflict = config_set_binding("CLEAR_SCREEN", "Ctrl+H", err, sizeof(err));
    TEST_ASSERT(!conflict && strstr(err, "Conflict") != NULL, "Conflict reported when binding already-bound key");

    /* Restore default */
    config_set_binding("MOVE_HOME", "Ctrl+A", NULL, 0);
}

int main(void) {
    printf("===========================================\n");
    printf("  RUNNING TERMINATOR UNIT & ENGINE TESTS   \n");
    printf("===========================================\n\n");

    test_history_search();
    test_autocomplete();
    test_script_interpreter();
    test_quoting_and_substitutions();
    test_config_hotkeys();

    printf("\n===========================================\n");
    printf("  TEST RESULTS: %d PASSED, %d FAILED\n", g_tests_passed, g_tests_failed);
    printf("===========================================\n");

    return (g_tests_failed == 0) ? 0 : 1;
}
