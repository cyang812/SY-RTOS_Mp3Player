#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_upload.h"

_Static_assert(sizeof(NetUpload) <= 560U, "NetUpload exceeds SRAM1 budget");

#define FAKE_FILE_CAP 256U

typedef struct {
    char begin_fat[NET_UPLOAD_PATH_MAX];
    char begin_part[NET_UPLOAD_PART_PATH_MAX];
    uint32_t begin_expected;
    char commit_part[NET_UPLOAD_PART_PATH_MAX];
    char commit_fat[NET_UPLOAD_PATH_MAX];
    char last_abort_part[NET_UPLOAD_PART_PATH_MAX];

    uint32_t begin_calls;
    uint32_t write_calls;
    uint32_t commit_calls;
    uint32_t abort_calls;
    uint32_t get_space_calls;

    int begin_rc;
    const char *begin_err;
    int write_rc;
    uint32_t fail_write_on_call;
    const char *write_err;
    int commit_rc;
    const char *commit_err;

    bool has_space;
    bool get_space_ok;
    uint64_t free_bytes;
    uint64_t total_bytes;

    uint8_t part_buf[FAKE_FILE_CAP];
    size_t part_len;
    bool part_exists;

    uint8_t final_buf[FAKE_FILE_CAP];
    size_t final_len;
    bool final_exists;
    char final_name[NET_UPLOAD_PATH_MAX];

    const NetUpload *upload_ptr;
    NetUploadState state_in_abort;
} FakeUploadIo;

static FakeUploadIo s_env;
static NetUpload s_upload;

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (dst == NULL || cap == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1U;
    }
    if (n > 0U) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static int fake_begin(void *ctx, const char *fat_path, const char *part_path,
                      uint32_t expected_size, char *err_msg, size_t err_cap)
{
    FakeUploadIo *env = (FakeUploadIo *)ctx;
    env->begin_calls++;
    copy_cstr(env->begin_fat, sizeof(env->begin_fat), fat_path);
    copy_cstr(env->begin_part, sizeof(env->begin_part), part_path);
    env->begin_expected = expected_size;
    if (env->begin_rc != 200) {
        copy_cstr(err_msg, err_cap, env->begin_err);
        return env->begin_rc;
    }
    env->part_exists = true;
    env->part_len = 0U;
    memset(env->part_buf, 0, sizeof(env->part_buf));
    return 200;
}

static int fake_write(void *ctx, const uint8_t *data, size_t len,
                      char *err_msg, size_t err_cap)
{
    FakeUploadIo *env = (FakeUploadIo *)ctx;
    env->write_calls++;
    if (env->write_rc != 200 &&
        (env->fail_write_on_call == 0U || env->write_calls == env->fail_write_on_call)) {
        copy_cstr(err_msg, err_cap, env->write_err);
        return env->write_rc;
    }
    assert(env->part_exists);
    if (env->part_len + len <= sizeof(env->part_buf)) {
        memcpy(env->part_buf + env->part_len, data, len);
    }
    env->part_len += len;
    return 200;
}

static int fake_commit(void *ctx, const char *part_path, const char *fat_path,
                       char *err_msg, size_t err_cap)
{
    FakeUploadIo *env = (FakeUploadIo *)ctx;
    env->commit_calls++;
    copy_cstr(env->commit_part, sizeof(env->commit_part), part_path);
    copy_cstr(env->commit_fat, sizeof(env->commit_fat), fat_path);
    if (env->commit_rc != 200) {
        copy_cstr(err_msg, err_cap, env->commit_err);
        return env->commit_rc;
    }
    assert(env->part_exists);
    env->final_exists = true;
    env->final_len = env->part_len;
    if (env->part_len <= sizeof(env->final_buf)) {
        memcpy(env->final_buf, env->part_buf, env->part_len);
    }
    copy_cstr(env->final_name, sizeof(env->final_name), fat_path);
    env->part_exists = false;
    env->part_len = 0U;
    return 200;
}

static void fake_abort(void *ctx, const char *part_path)
{
    FakeUploadIo *env = (FakeUploadIo *)ctx;
    env->abort_calls++;
    copy_cstr(env->last_abort_part, sizeof(env->last_abort_part), part_path);
    if (env->upload_ptr != NULL) {
        env->state_in_abort = net_upload_state(env->upload_ptr);
    }
    env->part_exists = false;
    env->part_len = 0U;
}

static bool fake_get_space(void *ctx, uint64_t *free_bytes, uint64_t *total_bytes)
{
    FakeUploadIo *env = (FakeUploadIo *)ctx;
    env->get_space_calls++;
    if (!env->get_space_ok) {
        return false;
    }
    if (free_bytes != NULL) {
        *free_bytes = env->free_bytes;
    }
    if (total_bytes != NULL) {
        *total_bytes = env->total_bytes;
    }
    return true;
}

static void reset_env(bool with_space_cb)
{
    NetUploadIo io;
    memset(&s_env, 0, sizeof(s_env));
    s_env.begin_rc = 200;
    s_env.write_rc = 200;
    s_env.commit_rc = 200;
    s_env.has_space = with_space_cb;
    s_env.get_space_ok = true;
    s_env.free_bytes = 64ULL * 1024ULL * 1024ULL;
    s_env.total_bytes = 128ULL * 1024ULL * 1024ULL;
    s_env.upload_ptr = &s_upload;

    memset(&io, 0, sizeof(io));
    io.begin = fake_begin;
    io.write = fake_write;
    io.commit = fake_commit;
    io.abort = fake_abort;
    if (with_space_cb) {
        io.get_space = fake_get_space;
    }
    net_upload_init(&s_upload, &io, &s_env);
}

static bool validate_q(const char *q, size_t q_len,
                       char *fat, size_t fat_cap,
                       char *disp, size_t disp_cap,
                       char *part, size_t part_cap,
                       bool *rescan,
                       char *err, size_t err_cap)
{
    return net_upload_validate_path(q, q_len, fat, fat_cap, disp, disp_cap,
                                    part, part_cap, rescan, err, err_cap);
}

static bool validate_ok(const char *q, const char *exp_fat, const char *exp_disp,
                        const char *exp_part, bool exp_rescan)
{
    char fat[NET_UPLOAD_PATH_MAX];
    char disp[NET_UPLOAD_PATH_MAX];
    char part[NET_UPLOAD_PART_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
    bool rescan = true;

    if (!validate_q(q, strlen(q), fat, sizeof(fat), disp, sizeof(disp),
                    part, sizeof(part), &rescan, err, sizeof(err))) {
        fprintf(stderr, "Unexpected reject for '%s': %s\n", q, err);
        return false;
    }
    assert(strcmp(fat, exp_fat) == 0);
    assert(strcmp(disp, exp_disp) == 0);
    assert(strcmp(part, exp_part) == 0);
    assert(rescan == exp_rescan);
    return true;
}

static void assert_reject(const char *q)
{
    char fat[NET_UPLOAD_PATH_MAX];
    char disp[NET_UPLOAD_PATH_MAX];
    char part[NET_UPLOAD_PART_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
    bool rescan = true;

    memset(fat, 'X', sizeof(fat));
    memset(disp, 'X', sizeof(disp));
    memset(part, 'X', sizeof(part));
    memset(err, 0, sizeof(err));
    assert(!validate_q(q, strlen(q), fat, sizeof(fat), disp, sizeof(disp),
                       part, sizeof(part), &rescan, err, sizeof(err)));
    assert(err[0] != '\0');
    assert(fat[0] == '\0');
    assert(disp[0] == '\0');
    assert(part[0] == '\0');
    assert(!rescan);
}

static void test_validate_cjk_and_literal_plus(void)
{
    /* 20 CJK UTF-8 chars (60 raw bytes, 180 percent-encoded bytes > 128 B). */
    const char *cjk_q =
        "path=%2Fupload%2F"
        "%E6%B5%8B%E8%AF%95%E4%B8%AD%E6%96%87%E6%AD%8C%E6%9B%B2"
        "%E5%90%8D%E7%A7%B0%E9%95%BF%E5%BA%A6%E8%B6%85%E8%BF%87"
        "%E4%B8%80%E7%99%BE%E4%BA%8C%E5%8D%81%E5%85%AB%E5%AD%97"
        "%E8%8A%82%E5%95%8A.mp3&rescan=1";
    const char *exp_disp =
        "/upload/"
        "\xE6\xB5\x8B\xE8\xAF\x95\xE4\xB8\xAD\xE6\x96\x87\xE6\xAD\x8C\xE6\x9B\xB2"
        "\xE5\x90\x8D\xE7\xA7\xB0\xE9\x95\xBF\xE5\xBA\xA6\xE8\xB6\x85\xE8\xBF\x87"
        "\xE4\xB8\x80\xE7\x99\xBE\xE4\xBA\x8C\xE5\x8D\x81\xE5\x85\xAB\xE5\xAD\x97"
        "\xE8\x8A\x82\xE5\x95\x8A.mp3";
    const char *exp_fat =
        "0:/upload/"
        "\xE6\xB5\x8B\xE8\xAF\x95\xE4\xB8\xAD\xE6\x96\x87\xE6\xAD\x8C\xE6\x9B\xB2"
        "\xE5\x90\x8D\xE7\xA7\xB0\xE9\x95\xBF\xE5\xBA\xA6\xE8\xB6\x85\xE8\xBF\x87"
        "\xE4\xB8\x80\xE7\x99\xBE\xE4\xBA\x8C\xE5\x8D\x81\xE5\x85\xAB\xE5\xAD\x97"
        "\xE8\x8A\x82\xE5\x95\x8A.mp3";
    const char *exp_part =
        "0:/upload/"
        "\xE6\xB5\x8B\xE8\xAF\x95\xE4\xB8\xAD\xE6\x96\x87\xE6\xAD\x8C\xE6\x9B\xB2"
        "\xE5\x90\x8D\xE7\xA7\xB0\xE9\x95\xBF\xE5\xBA\xA6\xE8\xB6\x85\xE8\xBF\x87"
        "\xE4\xB8\x80\xE7\x99\xBE\xE4\xBA\x8C\xE5\x8D\x81\xE5\x85\xAB\xE5\xAD\x97"
        "\xE8\x8A\x82\xE5\x95\x8A.mp3.part";

    /* Non-NUL-terminated slice check with trailing garbage bytes. */
    const char *raw_with_garbage = "foo=bar&path=/a+b+c.mp3&rescan=true&GARBAGE_NOT_PART_OF_SLICE";
    const size_t slice_len = strlen("foo=bar&path=/a+b+c.mp3&rescan=true");
    char fat[NET_UPLOAD_PATH_MAX];
    char disp[NET_UPLOAD_PATH_MAX];
    char part[NET_UPLOAD_PART_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
    bool rescan = false;

    assert(strlen(cjk_q) > 180U);
    assert(validate_ok(cjk_q, exp_fat, exp_disp, exp_part, true));

    assert(validate_q(raw_with_garbage, slice_len,
                      fat, sizeof(fat), disp, sizeof(disp),
                      part, sizeof(part), &rescan, err, sizeof(err)));
    assert(strcmp(fat, "0:/a+b+c.mp3") == 0);
    assert(strcmp(disp, "/a+b+c.mp3") == 0);
    assert(strcmp(part, "0:/a+b+c.mp3.part") == 0);
    assert(rescan);

    /* Literal '+' preserved and '%20' decoded to space inside name. */
    assert(validate_ok("path=/upload/R%26B+Hits%2001.MP3&rescan=0",
                       "0:/upload/R&B+Hits 01.MP3",
                       "/upload/R&B+Hits 01.MP3",
                       "0:/upload/R&B+Hits 01.MP3.part",
                       false));

    /* Optional leading 0: stripped, missing leading '/' normalized, depth 2 allowed. */
    assert(validate_ok("path=0:/upload/sub/track.flac",
                       "0:/upload/sub/track.flac",
                       "/upload/sub/track.flac",
                       "0:/upload/sub/track.flac.part",
                       false));
    assert(validate_ok("path=song.mp3",
                       "0:/song.mp3",
                       "/song.mp3",
                       "0:/song.mp3.part",
                       false));
    assert(validate_ok("rescan=1&path=upload/sub/cover.PNG",
                       "0:/upload/sub/cover.PNG",
                       "/upload/sub/cover.PNG",
                       "0:/upload/sub/cover.PNG.part",
                       true));
}

static void test_validate_extensions_and_rejections(void)
{
    static const char *const k_allowed[] = {
        "path=/t.mp3",  "path=/t.MP3",  "path=/t.wav",  "path=/t.aif",
        "path=/t.aiff", "path=/t.flac", "path=/t.m4a",  "path=/t.ape",
        "path=/t.lrc",  "path=/t.jpg",  "path=/t.jpeg", "path=/t.png",
        "path=/a.b.mp3", "path=/sub/my.song.AiFf"
    };
    size_t i;
    char long_q[260];
    char fat[NET_UPLOAD_PATH_MAX];
    char disp[NET_UPLOAD_PATH_MAX];
    char part[NET_UPLOAD_PART_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
    bool rescan = false;

    for (i = 0U; i < sizeof(k_allowed) / sizeof(k_allowed[0]); i++) {
        assert(net_upload_validate_path(k_allowed[i], strlen(k_allowed[i]),
                                        fat, sizeof(fat), disp, sizeof(disp),
                                        part, sizeof(part), &rescan, err, sizeof(err)));
    }

    /* Missing / duplicate empty path */
    assert_reject("");
    assert_reject("rescan=1");
    assert_reject("path=");
    assert_reject("path=&rescan=1");
    assert_reject("path=/ok.mp3&path=");
    assert_reject("path=/ok.mp3&path=/other.mp3");

    /* Malformed percent encoding & NUL byte */
    assert_reject("path=/bad%2.mp3");
    assert_reject("path=/bad%.mp3");
    assert_reject("path=/bad%ZZ.mp3");
    assert_reject("path=/bad%2G.mp3");
    assert_reject("path=/bad%00.mp3");

    /* Embedded raw NUL byte in query slice */
    {
        static const char raw_nul[] = "path=/a\0b.mp3";
        assert(!validate_q(raw_nul, sizeof(raw_nul) - 1U,
                           fat, sizeof(fat), disp, sizeof(disp),
                           part, sizeof(part), &rescan, err, sizeof(err)));
    }

    /* Traversal, empty segments, trailing slash, depth > 2 */
    assert_reject("path=/../bad.mp3");
    assert_reject("path=/upload/../bad.mp3");
    assert_reject("path=/%2e%2e/bad.mp3");
    assert_reject("path=/./bad.mp3");
    assert_reject("path=/upload/./bad.mp3");
    assert_reject("path=/");
    assert_reject("path=0:/");
    assert_reject("path=/upload/");
    assert_reject("path=//song.mp3");
    assert_reject("path=/upload//song.mp3");
    assert_reject("path=/a/b/c/song.mp3");

    /* Forbidden characters and trailing dot/space */
    assert_reject("path=/a\\b.mp3");
    assert_reject("path=/a%5Cb.mp3");
    assert_reject("path=/C:/song.mp3");
    assert_reject("path=/0:song.mp3");
    assert_reject("path=/sub/a:b.mp3");
    assert_reject("path=/a*b.mp3");
    assert_reject("path=/a?b.mp3");
    assert_reject("path=/a\"b.mp3");
    assert_reject("path=/a<b.mp3");
    assert_reject("path=/a>b.mp3");
    assert_reject("path=/a|b.mp3");
    assert_reject("path=/a%01b.mp3");
    assert_reject("path=/a%1Fb.mp3");
    assert_reject("path=/a%7Fb.mp3");
    assert_reject("path=/dir./song.mp3");
    assert_reject("path=/dir /song.mp3");
    assert_reject("path=/song.mp3.");
    assert_reject("path=/song.mp3 ");

    /* Disallowed extensions and missing stem */
    assert_reject("path=/bad.exe");
    assert_reject("path=/bad.bin");
    assert_reject("path=/bad.mp3.txt");
    assert_reject("path=/noext");
    assert_reject("path=/.mp3");
    assert_reject("path=/upload/.flac");

    /* Exact path length boundary: fat = "0:/" (3) + stem (184) + ".mp3" (4) = 191 (OK), 192 (FAIL) */
    memcpy(long_q, "path=/", 6U);
    memset(long_q + 6U, 'a', 184U);
    memcpy(long_q + 190U, ".mp3", 5U);
    assert(validate_q(long_q, strlen(long_q),
                      fat, sizeof(fat), disp, sizeof(disp),
                      part, sizeof(part), &rescan, err, sizeof(err)));
    assert(strlen(fat) == 191U);
    assert(strlen(part) == 196U);

    memcpy(long_q, "path=/", 6U);
    memset(long_q + 6U, 'a', 185U);
    memcpy(long_q + 191U, ".mp3", 5U);
    assert_reject(long_q);

    /* Caller part_cap too small (16 B cannot hold 16-char "0:/song.mp3.part" + NUL; 17 B fits) */
    assert(!validate_q("path=/song.mp3", 14U,
                       fat, sizeof(fat), disp, sizeof(disp),
                       part, 16U, &rescan, err, sizeof(err)));
    assert(part[0] == '\0');
    assert(validate_q("path=/song.mp3", 14U,
                      fat, 12U, disp, 10U,
                      part, 17U, &rescan, err, sizeof(err)));
    assert(strcmp(part, "0:/song.mp3.part") == 0);
    assert(!validate_q("path=/song.mp3", 14U,
                       fat, 11U, disp, sizeof(disp),
                       part, sizeof(part), &rescan, err, sizeof(err)));
    assert(!validate_q("path=/song.mp3", 14U,
                       fat, sizeof(fat), disp, 9U,
                       part, sizeof(part), &rescan, err, sizeof(err)));
}

static void test_size_and_space_limits(void)
{
    char err[NET_UPLOAD_ERR_MAX];
    const char *q = "path=/upload/song.mp3";

    reset_env(true);
    assert(net_upload_begin(&s_upload, q, strlen(q), 0U, err, sizeof(err)) == 400);
    assert(s_env.begin_calls == 0U && s_env.get_space_calls == 0U);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_IDLE);

    assert(net_upload_begin(&s_upload, q, strlen(q),
                            NET_UPLOAD_MAX_BYTES + 1U, err, sizeof(err)) == 413);
    assert(s_env.begin_calls == 0U && s_env.get_space_calls == 0U);

    /* Free space 1 byte short of content_length + NET_UPLOAD_SPACE_MARGIN -> 507 */
    s_env.free_bytes = (uint64_t)1024U + NET_UPLOAD_SPACE_MARGIN - 1U;
    assert(net_upload_begin(&s_upload, q, strlen(q), 1024U, err, sizeof(err)) == 507);
    assert(s_env.begin_calls == 0U && s_env.get_space_calls == 1U);

    /* Exactly content_length + NET_UPLOAD_SPACE_MARGIN -> 200 */
    s_env.free_bytes = (uint64_t)1024U + NET_UPLOAD_SPACE_MARGIN;
    assert(net_upload_begin(&s_upload, q, strlen(q), 1024U, err, sizeof(err)) == 200);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_RECEIVING);
    assert(strcmp(s_env.begin_fat, "0:/upload/song.mp3") == 0);
    assert(strcmp(s_env.begin_part, "0:/upload/song.mp3.part") == 0);
    assert(s_env.begin_expected == 1024U);

    /* Concurrent begin -> 409 */
    assert(net_upload_begin(&s_upload, q, strlen(q), 100U, err, sizeof(err)) == 409);
    assert(s_env.begin_calls == 1U);

    net_upload_abort(&s_upload);
    assert(s_env.abort_calls == 1U);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_IDLE);

    /* get_space returning false -> 500 without calling begin */
    reset_env(true);
    s_env.get_space_ok = false;
    assert(net_upload_begin(&s_upload, q, strlen(q), 100U, err, sizeof(err)) == 500);
    assert(s_env.begin_calls == 0U);

    /* begin returning non-200 does not call abort and leaves state IDLE */
    reset_env(false);
    s_env.begin_rc = 409;
    s_env.begin_err = "usb msc active";
    assert(net_upload_begin(&s_upload, q, strlen(q), 100U, err, sizeof(err)) == 409);
    assert(strcmp(err, "usb msc active") == 0);
    assert(s_env.abort_calls == 0U);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_IDLE);
}

static void test_streaming_commit_and_status(void)
{
    static const uint8_t payload[] = "ID3\x03\x00HELLO_STREAMING_MP3_PAYLOAD!";
    const size_t total = sizeof(payload) - 1U;
    const char *q = "path=/upload/test.mp3";
    char err[NET_UPLOAD_ERR_MAX];
    NetUploadStatus st;

    reset_env(true);
    assert(strcmp(net_upload_state_name(NET_UPLOAD_IDLE), "IDLE") == 0);
    assert(strcmp(net_upload_state_name(NET_UPLOAD_RECEIVING), "RECEIVING") == 0);
    assert(strcmp(net_upload_state_name(NET_UPLOAD_DONE), "DONE") == 0);
    assert(strcmp(net_upload_state_name(NET_UPLOAD_ERROR), "ERROR") == 0);

    assert(net_upload_begin(&s_upload, q, strlen(q), (uint32_t)total, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, payload, 0U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, payload, 7U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, payload + 7U, 10U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, payload + 17U, total - 17U, err, sizeof(err)) == 200);

    net_upload_get_status(&s_upload, &st);
    assert(st.state == NET_UPLOAD_RECEIVING);
    assert(st.received == (uint32_t)total);
    assert(st.total == (uint32_t)total);
    assert(strcmp(st.path, "/upload/test.mp3") == 0);
    assert(st.err[0] == '\0');
    assert(!s_env.final_exists);

    assert(net_upload_finish(&s_upload, err, sizeof(err)) == 200);
    assert(s_env.commit_calls == 1U);
    assert(s_env.abort_calls == 0U);
    assert(strcmp(s_env.commit_part, "0:/upload/test.mp3.part") == 0);
    assert(strcmp(s_env.commit_fat, "0:/upload/test.mp3") == 0);
    assert(s_env.final_exists && !s_env.part_exists);
    assert(s_env.final_len == total);
    assert(memcmp(s_env.final_buf, payload, total) == 0);

    net_upload_get_status(&s_upload, &st);
    assert(st.state == NET_UPLOAD_DONE);
    assert(st.err[0] == '\0');

    /* Idempotent abort after DONE does nothing */
    net_upload_abort(&s_upload);
    assert(s_env.abort_calls == 0U);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_DONE);

    /* write/finish rejected when not RECEIVING */
    assert(net_upload_write(&s_upload, payload, 1U, err, sizeof(err)) == 409);
    assert(net_upload_finish(&s_upload, err, sizeof(err)) == 409);
}

static void test_errors_abort_and_overwrite_safety(void)
{
    static const uint8_t old_data[] = "EXISTING_GOOD_TRACK";
    static const uint8_t new_data[] = "BROKEN_REPLACEMENT";
    const char *q = "path=/upload/song.mp3";
    char err[NET_UPLOAD_ERR_MAX];
    NetUploadStatus st;

    /* Incomplete upload -> 400 + abort, old file preserved */
    reset_env(true);
    s_env.final_exists = true;
    s_env.final_len = sizeof(old_data) - 1U;
    memcpy(s_env.final_buf, old_data, s_env.final_len);

    assert(net_upload_begin(&s_upload, q, strlen(q), 20U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data, 10U, err, sizeof(err)) == 200);
    assert(net_upload_finish(&s_upload, err, sizeof(err)) == 400);
    assert(s_env.abort_calls == 1U);
    assert(s_env.state_in_abort == NET_UPLOAD_ERROR);
    assert(strcmp(s_env.last_abort_part, "0:/upload/song.mp3.part") == 0);
    assert(!s_env.part_exists && s_env.final_exists);
    assert(memcmp(s_env.final_buf, old_data, s_env.final_len) == 0);
    net_upload_get_status(&s_upload, &st);
    assert(st.state == NET_UPLOAD_ERROR);
    assert(st.err[0] != '\0');
    net_upload_abort(&s_upload);
    assert(s_env.abort_calls == 1U); /* idempotent */

    /* Body overflow -> 400 + abort */
    reset_env(true);
    assert(net_upload_begin(&s_upload, q, strlen(q), 10U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data, 6U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data, 5U, err, sizeof(err)) == 400);
    assert(s_env.abort_calls == 1U);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_ERROR);

    /* Write I/O error -> 500 + abort, old file preserved */
    reset_env(true);
    s_env.final_exists = true;
    s_env.final_len = sizeof(old_data) - 1U;
    memcpy(s_env.final_buf, old_data, s_env.final_len);
    s_env.write_rc = 500;
    s_env.fail_write_on_call = 2U;
    s_env.write_err = "sd write failed";

    assert(net_upload_begin(&s_upload, q, strlen(q), 12U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data, 6U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data + 6U, 6U, err, sizeof(err)) == 500);
    assert(strcmp(err, "sd write failed") == 0);
    assert(s_env.abort_calls == 1U);
    assert(!s_env.part_exists && s_env.final_exists);
    assert(memcmp(s_env.final_buf, old_data, s_env.final_len) == 0);

    /* Commit error -> 500 + abort, old file preserved */
    reset_env(true);
    s_env.final_exists = true;
    s_env.final_len = sizeof(old_data) - 1U;
    memcpy(s_env.final_buf, old_data, s_env.final_len);
    s_env.commit_rc = 500;
    s_env.commit_err = "rename failed";

    assert(net_upload_begin(&s_upload, q, strlen(q), 8U, err, sizeof(err)) == 200);
    assert(net_upload_write(&s_upload, new_data, 8U, err, sizeof(err)) == 200);
    assert(net_upload_finish(&s_upload, err, sizeof(err)) == 500);
    assert(strcmp(err, "rename failed") == 0);
    assert(s_env.abort_calls == 1U);
    assert(!s_env.part_exists && s_env.final_exists);
    assert(memcmp(s_env.final_buf, old_data, s_env.final_len) == 0);

    /* Explicit abort on disconnect transitions RECEIVING -> IDLE once */
    reset_env(true);
    assert(net_upload_begin(&s_upload, q, strlen(q), 16U, err, sizeof(err)) == 200);
    net_upload_abort(&s_upload);
    assert(s_env.abort_calls == 1U);
    assert(s_env.state_in_abort == NET_UPLOAD_IDLE);
    assert(net_upload_state(&s_upload) == NET_UPLOAD_IDLE);
    net_upload_abort(&s_upload);
    assert(s_env.abort_calls == 1U);
    net_upload_get_status(&s_upload, &st);
    assert(st.state == NET_UPLOAD_IDLE && st.received == 0U && st.total == 0U && st.path[0] == '\0');
}

int main(void)
{
    test_validate_cjk_and_literal_plus();
    test_validate_extensions_and_rejections();
    test_size_and_space_limits();
    test_streaming_commit_and_status();
    test_errors_abort_and_overwrite_safety();
    puts("PASS: net_upload validation, streaming, commit, abort, and overwrite safety");
    return 0;
}
