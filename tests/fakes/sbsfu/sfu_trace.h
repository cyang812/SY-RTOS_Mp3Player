#ifndef SFU_TRACE_H
#define SFU_TRACE_H

void test_sbsfu_trace(const char *format, ...);
#define TRACE(...) test_sbsfu_trace(__VA_ARGS__)

#endif
