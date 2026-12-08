#ifndef LOG_H
#define LOG_H

#include <stdint.h>

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#ifndef OS_LOG_CAP
#define OS_LOG_CAP 64u
#endif
#ifndef OS_LOG_LEN
#define OS_LOG_LEN 48u
#endif

void os_log_init(void);
void os_log_clear(void);
void os_log(const char *tag, const char *fmt, ...);
uint16_t os_log_count(void);
uint32_t os_log_seq_next(void);
uint32_t os_log_oldest_seq(void);
const char *os_log_line(uint16_t idx_from_oldest);
void os_log_dump_usb(void);
#else
#define os_log_init()       ((void)0)
#define os_log_clear()      ((void)0)
#define os_log(tag, ...)    ((void)0)
#define os_log_count()      (0u)
#define os_log_seq_next()   (0u)
#define os_log_oldest_seq() (0u)
#define os_log_line(i)      ("")
#define os_log_dump_usb()   ((void)0)
#endif

#endif /* LOG_H */
