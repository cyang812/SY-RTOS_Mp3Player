#ifndef NET_UPLOAD_H
#define NET_UPLOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_UPLOAD_PATH_MAX       192U
#define NET_UPLOAD_PART_PATH_MAX  (NET_UPLOAD_PATH_MAX + 5U)
#define NET_UPLOAD_ERR_MAX        64U
#define NET_UPLOAD_MAX_BYTES      (512UL * 1024UL * 1024UL)
#define NET_UPLOAD_SPACE_MARGIN   (64UL * 1024UL)

typedef enum {
    NET_UPLOAD_IDLE = 0,
    NET_UPLOAD_RECEIVING,
    NET_UPLOAD_DONE,
    NET_UPLOAD_ERROR
} NetUploadState;

typedef struct {
    int (*begin)(void *ctx, const char *fat_path, const char *part_path,
                 uint32_t expected_size, char *err_msg, size_t err_cap);
    int (*write)(void *ctx, const uint8_t *data, size_t len,
                 char *err_msg, size_t err_cap);
    int (*commit)(void *ctx, const char *part_path, const char *fat_path,
                  char *err_msg, size_t err_cap);
    void (*abort)(void *ctx, const char *part_path);
    bool (*get_space)(void *ctx, uint64_t *free_bytes, uint64_t *total_bytes);
} NetUploadIo;

typedef struct {
    NetUploadState state;
    uint32_t received;
    uint32_t total;
    char path[NET_UPLOAD_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
} NetUploadStatus;

typedef struct {
    NetUploadIo io;
    void *io_ctx;
    NetUploadState state;
    uint32_t received;
    uint32_t total;
    char fat_path[NET_UPLOAD_PATH_MAX];
    char part_path[NET_UPLOAD_PART_PATH_MAX];
    char err[NET_UPLOAD_ERR_MAX];
} NetUpload;

bool net_upload_validate_path(const char *raw_query, size_t raw_query_len,
                              char *fat_path_out, size_t fat_cap,
                              char *disp_path_out, size_t disp_cap,
                              char *part_path_out, size_t part_cap,
                              bool *rescan_out,
                              char *err_out, size_t err_cap);

void net_upload_init(NetUpload *u, const NetUploadIo *io, void *io_ctx);
int net_upload_begin(NetUpload *u, const char *raw_query, size_t raw_query_len,
                     uint32_t content_length, char *err_out, size_t err_cap);
int net_upload_write(NetUpload *u, const uint8_t *data, size_t len,
                     char *err_out, size_t err_cap);
int net_upload_finish(NetUpload *u, char *err_out, size_t err_cap);
void net_upload_abort(NetUpload *u);
NetUploadState net_upload_state(const NetUpload *u);
const char *net_upload_state_name(NetUploadState state);
void net_upload_get_status(const NetUpload *u, NetUploadStatus *out);

#endif /* NET_UPLOAD_H */
