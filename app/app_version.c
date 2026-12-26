#include "app_version.h"
#include <stddef.h>

_Static_assert(APP_VERSION_MAJOR >= 0 && APP_VERSION_MAJOR <= 65535, "APP_VERSION_MAJOR out of range");
_Static_assert(APP_VERSION_MINOR >= 0 && APP_VERSION_MINOR <= 65535, "APP_VERSION_MINOR out of range");
_Static_assert(APP_VERSION_PATCH >= 0 && APP_VERSION_PATCH <= 65535, "APP_VERSION_PATCH out of range");
_Static_assert(APP_SECURITY_COUNTER >= 0 && APP_SECURITY_COUNTER <= 65535, "APP_SECURITY_COUNTER out of range");
_Static_assert(sizeof(AppVersionDescriptor) == 36U, "AppVersionDescriptor binary layout must be 36 bytes");

#ifdef __ICCARM__
__root
#endif
const AppVersionDescriptor app_version_record = {
    { 'S', 'Y', 'F', 'W', 'V', 'E', 'R', '\0' },
    (uint16_t)(APP_VERSION_MAJOR),
    (uint16_t)(APP_VERSION_MINOR),
    (uint16_t)(APP_VERSION_PATCH),
    (uint16_t)(APP_SECURITY_COUNTER),
    APP_VERSION_STRING
};

const AppVersionDescriptor *app_version_descriptor(void)
{
    return &app_version_record;
}

const char *app_version_string(void)
{
    return app_version_record.text;
}

uint16_t app_version_security_counter(void)
{
    return app_version_record.security_counter;
}

const char *app_build_timestamp(void)
{
    return __DATE__ " " __TIME__;
}

const char *app_build_host(void)
{
    return APP_BUILD_HOST;
}

static bool parse_u16_part(const char **cursor, char terminator, uint16_t *out)
{
    const char *p = *cursor;
    uint32_t val = 0U;
    size_t digits = 0U;

    if (p == NULL || *p < '0' || *p > '9') {
        return false;
    }
    if (*p == '0' && p[1] >= '0' && p[1] <= '9') {
        return false;
    }
    while (*p >= '0' && *p <= '9') {
        val = val * 10U + (uint32_t)(unsigned char)(*p - '0');
        if (val > 65535U) {
            return false;
        }
        ++p;
        ++digits;
    }
    if (digits == 0U || *p != terminator) {
        return false;
    }
    *out = (uint16_t)val;
    *cursor = (terminator == '\0') ? p : (p + 1);
    return true;
}

bool app_version_parse_semver(const char *text, uint16_t *major, uint16_t *minor, uint16_t *patch)
{
    const char *cursor = text;
    uint16_t a = 0U;
    uint16_t b = 0U;
    uint16_t c = 0U;

    if (text == NULL || major == NULL || minor == NULL || patch == NULL) {
        return false;
    }
    if (!parse_u16_part(&cursor, '.', &a) ||
        !parse_u16_part(&cursor, '.', &b) ||
        !parse_u16_part(&cursor, '\0', &c)) {
        return false;
    }
    *major = a;
    *minor = b;
    *patch = c;
    return true;
}
