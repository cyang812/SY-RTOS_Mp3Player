#ifndef APP_VERSION_H
#define APP_VERSION_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__has_include)
#if __has_include("app_version_gen.h")
#include "app_version_gen.h"
#endif
#endif

#ifndef APP_VERSION_MAJOR
#define APP_VERSION_MAJOR 1
#endif
#ifndef APP_VERSION_MINOR
#define APP_VERSION_MINOR 0
#endif
#ifndef APP_VERSION_PATCH
#define APP_VERSION_PATCH 0
#endif
#ifndef APP_SECURITY_COUNTER
#define APP_SECURITY_COUNTER 0
#endif
#ifndef APP_BUILD_HOST
#define APP_BUILD_HOST "local"
#endif

#define APP_VERSION_STR_INNER(x) #x
#define APP_VERSION_STR(x) APP_VERSION_STR_INNER(x)
#define APP_VERSION_STRING \
    APP_VERSION_STR(APP_VERSION_MAJOR) "." \
    APP_VERSION_STR(APP_VERSION_MINOR) "." \
    APP_VERSION_STR(APP_VERSION_PATCH)

#define APP_VERSION_TEXT_CAPACITY 20U

typedef struct {
    char magic[8];
    uint16_t major;
    uint16_t minor;
    uint16_t patch;
    uint16_t security_counter;
    char text[APP_VERSION_TEXT_CAPACITY];
} AppVersionDescriptor;

const AppVersionDescriptor *app_version_descriptor(void);
const char *app_version_string(void);
uint16_t app_version_security_counter(void);
const char *app_build_timestamp(void);
const char *app_build_host(void);
bool app_version_parse_semver(const char *text, uint16_t *major, uint16_t *minor, uint16_t *patch);

#endif
