#include "net_upload.h"

#include <string.h>

#define NET_UPLOAD_MAX_SEGMENTS 3U /* max 2 directories + 1 filename */

static const char *const k_allowed_exts[] = {
    ".mp3", ".wav", ".aif", ".aiff", ".flac", ".m4a",
    ".ape", ".lrc", ".jpg", ".jpeg", ".png"
};

static void copy_str(char *dst, size_t cap, const char *src)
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

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static bool eq_ci(const char *s, size_t len, const char *lit)
{
    size_t i;
    size_t lit_len = strlen(lit);

    if (len != lit_len) {
        return false;
    }
    for (i = 0U; i < len; i++) {
        if (ascii_lower(s[i]) != lit[i]) {
            return false;
        }
    }
    return true;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (int)(c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (int)(c - 'A');
    }
    return -1;
}

static bool is_forbidden_char(uint8_t c)
{
    if (c < 0x20U || c == 0x7FU) {
        return true;
    }
    switch (c) {
    case '\\':
    case ':':
    case '*':
    case '?':
    case '"':
    case '<':
    case '>':
    case '|':
        return true;
    default:
        return false;
    }
}

static bool has_allowed_ext(const char *name, size_t len)
{
    size_t i;
    size_t dot = len;

    for (i = len; i > 0U; i--) {
        if (name[i - 1U] == '.') {
            dot = i - 1U;
            break;
        }
    }
    if (dot == 0U || dot >= len) {
        return false;
    }
    for (i = 0U; i < sizeof(k_allowed_exts) / sizeof(k_allowed_exts[0]); i++) {
        if (eq_ci(name + dot, len - dot, k_allowed_exts[i])) {
            return true;
        }
    }
    return false;
}

static bool find_query_params(const char *raw_query, size_t raw_query_len,
                              const char **path_val_out, size_t *path_len_out,
                              bool *rescan_out,
                              char *err_out, size_t err_cap)
{
    size_t pos = 0U;
    bool seen_path = false;
    bool rescan = false;

    *path_val_out = NULL;
    *path_len_out = 0U;
    *rescan_out = false;

    if (raw_query == NULL || raw_query_len == 0U) {
        copy_str(err_out, err_cap, "missing path");
        return false;
    }

    while (pos < raw_query_len) {
        size_t amp = pos;
        size_t eq;
        const char *key;
        size_t key_len;
        const char *val;
        size_t val_len;

        while (amp < raw_query_len && raw_query[amp] != '&') {
            amp++;
        }
        if (amp == pos) {
            pos = amp + 1U;
            continue;
        }
        eq = pos;
        while (eq < amp && raw_query[eq] != '=') {
            eq++;
        }
        key = raw_query + pos;
        key_len = eq - pos;
        if (eq < amp) {
            val = raw_query + eq + 1U;
            val_len = amp - (eq + 1U);
        } else {
            val = raw_query + amp;
            val_len = 0U;
        }

        if (key_len == 4U && memcmp(key, "path", 4U) == 0) {
            if (val_len == 0U) {
                copy_str(err_out, err_cap, "missing path");
                return false;
            }
            if (seen_path) {
                copy_str(err_out, err_cap, "duplicate path");
                return false;
            }
            seen_path = true;
            *path_val_out = val;
            *path_len_out = val_len;
        } else if (key_len == 6U && memcmp(key, "rescan", 6U) == 0) {
            if ((val_len == 1U && val[0] == '1') || eq_ci(val, val_len, "true")) {
                rescan = true;
            } else if ((val_len == 1U && val[0] == '0') || eq_ci(val, val_len, "false")) {
                rescan = false;
            }
        }

        pos = amp + 1U;
    }

    if (!seen_path || *path_len_out == 0U) {
        copy_str(err_out, err_cap, "missing path");
        return false;
    }
    *rescan_out = rescan;
    return true;
}

static bool decode_path_value(const char *raw, size_t raw_len,
                              char *out, size_t out_cap, size_t *out_len,
                              char *err_out, size_t err_cap)
{
    size_t i = 0U;
    size_t n = 0U;

    while (i < raw_len) {
        uint8_t ch;
        if (raw[i] == '%') {
            int hi;
            int lo;
            if (i + 2U >= raw_len) {
                copy_str(err_out, err_cap, "bad encoding");
                return false;
            }
            hi = hex_nibble(raw[i + 1U]);
            lo = hex_nibble(raw[i + 2U]);
            if (hi < 0 || lo < 0) {
                copy_str(err_out, err_cap, "bad encoding");
                return false;
            }
            ch = (uint8_t)(((unsigned int)hi << 4U) | (unsigned int)lo);
            i += 3U;
        } else {
            /* Keep literal '+' intact in filenames. */
            ch = (uint8_t)raw[i];
            i += 1U;
        }
        if (ch == 0U) {
            copy_str(err_out, err_cap, "null byte in path");
            return false;
        }
        if (n + 1U >= out_cap) {
            copy_str(err_out, err_cap, "path too long");
            return false;
        }
        out[n++] = (char)ch;
    }
    out[n] = '\0';
    *out_len = n;
    return true;
}

static bool validate_rel_path(const char *rel, size_t rel_len,
                              char *err_out, size_t err_cap)
{
    size_t i;
    size_t pos;
    size_t seg_count = 0U;
    const char *last_seg = rel;
    size_t last_len = 0U;

    if (rel_len == 0U || rel[rel_len - 1U] == '/') {
        copy_str(err_out, err_cap, "missing filename");
        return false;
    }
    for (i = 0U; i < rel_len; i++) {
        if (is_forbidden_char((uint8_t)rel[i])) {
            copy_str(err_out, err_cap, "invalid character");
            return false;
        }
    }

    pos = (rel[0] == '/') ? 1U : 0U;
    while (pos <= rel_len) {
        size_t end = pos;
        size_t seg_len;
        const char *seg;

        while (end < rel_len && rel[end] != '/') {
            end++;
        }
        seg = rel + pos;
        seg_len = end - pos;
        if (seg_len == 0U) {
            copy_str(err_out, err_cap, "empty segment");
            return false;
        }
        if ((seg_len == 1U && seg[0] == '.') ||
            (seg_len == 2U && seg[0] == '.' && seg[1] == '.')) {
            copy_str(err_out, err_cap, "invalid segment");
            return false;
        }
        if (seg[seg_len - 1U] == '.' || seg[seg_len - 1U] == ' ') {
            copy_str(err_out, err_cap, "invalid segment");
            return false;
        }
        seg_count++;
        if (seg_count > NET_UPLOAD_MAX_SEGMENTS) {
            copy_str(err_out, err_cap, "path too deep");
            return false;
        }
        last_seg = seg;
        last_len = seg_len;
        if (end == rel_len) {
            break;
        }
        pos = end + 1U;
    }

    if (seg_count == 0U || !has_allowed_ext(last_seg, last_len)) {
        copy_str(err_out, err_cap, "unsupported extension");
        return false;
    }
    return true;
}

static void write_disp_path(char *dst, const char *rel, size_t rel_len, bool need_slash)
{
    size_t pos = 0U;

    if (need_slash) {
        dst[pos++] = '/';
    }
    memcpy(dst + pos, rel, rel_len);
    dst[pos + rel_len] = '\0';
}

static void write_fat_path(char *dst, const char *rel, size_t rel_len, bool need_slash)
{
    size_t pos = 2U;

    dst[0] = '0';
    dst[1] = ':';
    if (need_slash) {
        dst[pos++] = '/';
    }
    memcpy(dst + pos, rel, rel_len);
    dst[pos + rel_len] = '\0';
}

static void clear_output(char *dst, size_t cap)
{
    if (dst != NULL && cap > 0U) {
        dst[0] = '\0';
    }
}

static int fail_upload(NetUpload *u, int http_status, const char *msg,
                       char *err_out, size_t err_cap)
{
    u->state = NET_UPLOAD_ERROR;
    copy_str(u->err, sizeof(u->err), msg);
    copy_str(err_out, err_cap, msg);
    if (u->io.abort != NULL) {
        u->io.abort(u->io_ctx, u->part_path);
    }
    return http_status;
}

bool net_upload_validate_path(const char *raw_query, size_t raw_query_len,
                              char *fat_path_out, size_t fat_cap,
                              char *disp_path_out, size_t disp_cap,
                              char *part_path_out, size_t part_cap,
                              bool *rescan_out,
                              char *err_out, size_t err_cap)
{
    char decoded[NET_UPLOAD_PATH_MAX];
    const char *path_val = NULL;
    size_t path_val_len = 0U;
    size_t decoded_len = 0U;
    const char *rel;
    size_t rel_len;
    bool rescan = false;
    bool need_slash;
    size_t disp_len;
    size_t fat_len;
    size_t part_len;

    clear_output(fat_path_out, fat_cap);
    clear_output(disp_path_out, disp_cap);
    clear_output(part_path_out, part_cap);
    clear_output(err_out, err_cap);
    if (rescan_out != NULL) {
        *rescan_out = false;
    }

    if (!find_query_params(raw_query, raw_query_len,
                           &path_val, &path_val_len, &rescan,
                           err_out, err_cap)) {
        return false;
    }
    if (!decode_path_value(path_val, path_val_len,
                           decoded, sizeof(decoded), &decoded_len,
                           err_out, err_cap)) {
        return false;
    }

    rel = decoded;
    rel_len = decoded_len;
    if (rel_len >= 3U && rel[0] == '0' && rel[1] == ':' && rel[2] == '/') {
        rel += 2U;
        rel_len -= 2U;
    } else if (rel_len == 2U && rel[0] == '0' && rel[1] == ':') {
        copy_str(err_out, err_cap, "missing filename");
        return false;
    }

    if (!validate_rel_path(rel, rel_len, err_out, err_cap)) {
        return false;
    }

    need_slash = (rel[0] != '/');
    disp_len = rel_len + (need_slash ? 1U : 0U);
    fat_len = disp_len + 2U;
    part_len = fat_len + 5U;

    if (fat_len >= NET_UPLOAD_PATH_MAX || part_len >= NET_UPLOAD_PART_PATH_MAX ||
        (fat_path_out != NULL && fat_len >= fat_cap) ||
        (disp_path_out != NULL && disp_len >= disp_cap) ||
        (part_path_out != NULL && part_len >= part_cap)) {
        copy_str(err_out, err_cap, "path too long");
        return false;
    }

    if (fat_path_out != NULL) {
        write_fat_path(fat_path_out, rel, rel_len, need_slash);
    }
    if (disp_path_out != NULL) {
        write_disp_path(disp_path_out, rel, rel_len, need_slash);
    }
    if (part_path_out != NULL) {
        write_fat_path(part_path_out, rel, rel_len, need_slash);
        memcpy(part_path_out + fat_len, ".part", 6U);
    }
    if (rescan_out != NULL) {
        *rescan_out = rescan;
    }
    return true;
}

void net_upload_init(NetUpload *u, const NetUploadIo *io, void *io_ctx)
{
    if (u == NULL) {
        return;
    }
    memset(u, 0, sizeof(*u));
    if (io != NULL) {
        u->io = *io;
    }
    u->io_ctx = io_ctx;
    u->state = NET_UPLOAD_IDLE;
}

int net_upload_begin(NetUpload *u, const char *raw_query, size_t raw_query_len,
                     uint32_t content_length, char *err_out, size_t err_cap)
{
    char fat_path[NET_UPLOAD_PATH_MAX];
    char part_path[NET_UPLOAD_PART_PATH_MAX];
    char io_err[NET_UPLOAD_ERR_MAX];
    int rc;

    clear_output(err_out, err_cap);
    if (u == NULL) {
        copy_str(err_out, err_cap, "upload unavailable");
        return 500;
    }
    if (u->state == NET_UPLOAD_RECEIVING) {
        copy_str(err_out, err_cap, "upload busy");
        return 409;
    }
    if (!net_upload_validate_path(raw_query, raw_query_len,
                                  fat_path, sizeof(fat_path),
                                  NULL, 0U,
                                  part_path, sizeof(part_path),
                                  NULL,
                                  err_out, err_cap)) {
        return 400;
    }
    if (content_length == 0U) {
        copy_str(err_out, err_cap, "empty file");
        return 400;
    }
    if (content_length > NET_UPLOAD_MAX_BYTES) {
        copy_str(err_out, err_cap, "file too large");
        return 413;
    }
    if (u->io.get_space != NULL) {
        uint64_t free_bytes = 0U;
        uint64_t total_bytes = 0U;
        if (!u->io.get_space(u->io_ctx, &free_bytes, &total_bytes)) {
            copy_str(err_out, err_cap, "sd unavailable");
            return 500;
        }
        if (free_bytes < (uint64_t)content_length + (uint64_t)NET_UPLOAD_SPACE_MARGIN) {
            copy_str(err_out, err_cap, "insufficient space");
            return 507;
        }
    }
    if (u->io.begin == NULL) {
        copy_str(err_out, err_cap, "upload unavailable");
        return 500;
    }

    io_err[0] = '\0';
    rc = u->io.begin(u->io_ctx, fat_path, part_path, content_length,
                     io_err, sizeof(io_err));
    if (rc != 200) {
        copy_str(err_out, err_cap, (io_err[0] != '\0') ? io_err : "upload begin failed");
        return rc;
    }

    u->state = NET_UPLOAD_RECEIVING;
    u->received = 0U;
    u->total = content_length;
    copy_str(u->fat_path, sizeof(u->fat_path), fat_path);
    copy_str(u->part_path, sizeof(u->part_path), part_path);
    u->err[0] = '\0';
    return 200;
}

int net_upload_write(NetUpload *u, const uint8_t *data, size_t len,
                     char *err_out, size_t err_cap)
{
    char io_err[NET_UPLOAD_ERR_MAX];
    int rc;

    clear_output(err_out, err_cap);
    if (u == NULL) {
        copy_str(err_out, err_cap, "upload unavailable");
        return 500;
    }
    if (u->state != NET_UPLOAD_RECEIVING) {
        copy_str(err_out, err_cap, "upload not active");
        return 409;
    }
    if (len == 0U) {
        return 200;
    }
    if (data == NULL) {
        return fail_upload(u, 400, "null payload", err_out, err_cap);
    }
    if (len > (size_t)(u->total - u->received)) {
        return fail_upload(u, 400, "body overflow", err_out, err_cap);
    }
    if (u->io.write == NULL) {
        return fail_upload(u, 500, "upload unavailable", err_out, err_cap);
    }

    io_err[0] = '\0';
    rc = u->io.write(u->io_ctx, data, len, io_err, sizeof(io_err));
    if (rc != 200) {
        return fail_upload(u, rc, (io_err[0] != '\0') ? io_err : "write failed",
                           err_out, err_cap);
    }
    u->received += (uint32_t)len;
    return 200;
}

int net_upload_finish(NetUpload *u, char *err_out, size_t err_cap)
{
    char io_err[NET_UPLOAD_ERR_MAX];
    int rc;

    clear_output(err_out, err_cap);
    if (u == NULL) {
        copy_str(err_out, err_cap, "upload unavailable");
        return 500;
    }
    if (u->state != NET_UPLOAD_RECEIVING) {
        copy_str(err_out, err_cap, "upload not active");
        return 409;
    }
    if (u->received != u->total) {
        return fail_upload(u, 400, "incomplete upload", err_out, err_cap);
    }
    if (u->io.commit == NULL) {
        return fail_upload(u, 500, "upload unavailable", err_out, err_cap);
    }

    io_err[0] = '\0';
    rc = u->io.commit(u->io_ctx, u->part_path, u->fat_path, io_err, sizeof(io_err));
    if (rc != 200) {
        return fail_upload(u, rc, (io_err[0] != '\0') ? io_err : "commit failed",
                           err_out, err_cap);
    }
    u->state = NET_UPLOAD_DONE;
    u->err[0] = '\0';
    return 200;
}

void net_upload_abort(NetUpload *u)
{
    if (u == NULL || u->state != NET_UPLOAD_RECEIVING) {
        return;
    }
    u->state = NET_UPLOAD_IDLE;
    if (u->io.abort != NULL) {
        u->io.abort(u->io_ctx, u->part_path);
    }
    u->received = 0U;
    u->total = 0U;
    u->fat_path[0] = '\0';
    u->part_path[0] = '\0';
    u->err[0] = '\0';
}

NetUploadState net_upload_state(const NetUpload *u)
{
    return (u != NULL) ? u->state : NET_UPLOAD_IDLE;
}

const char *net_upload_state_name(NetUploadState state)
{
    switch (state) {
    case NET_UPLOAD_IDLE:      return "IDLE";
    case NET_UPLOAD_RECEIVING: return "RECEIVING";
    case NET_UPLOAD_DONE:      return "DONE";
    case NET_UPLOAD_ERROR:     return "ERROR";
    default:                   return "ERROR";
    }
}

void net_upload_get_status(const NetUpload *u, NetUploadStatus *out)
{
    const char *disp;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (u == NULL) {
        return;
    }
    out->state = u->state;
    out->received = u->received;
    out->total = u->total;
    disp = u->fat_path;
    if (disp[0] == '0' && disp[1] == ':' && disp[2] == '/') {
        disp += 2U;
    }
    copy_str(out->path, sizeof(out->path), disp);
    copy_str(out->err, sizeof(out->err), u->err);
}
