#ifndef LOG_H
#define LOG_H

#include <stdint.h>

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* 60 lines x 48 chars: the ring is retained in .noinit, and the SVC
 * stack budget assert (flash.ld) has only ~1 KB of slack -- every line
 * costs 48 B of it. 60 keeps the stack at ~1.2 KB. */
#ifndef OS_LOG_CAP
#define OS_LOG_CAP 60u
#endif
#ifndef OS_LOG_LEN
#define OS_LOG_LEN 48u
#endif

/* Severity for os_log_lvl(): a message is kept when its level is <= the
 * effective level (module override, else global; default INFO). */
#define OS_LOG_ERR  0u
#define OS_LOG_WARN 1u
#define OS_LOG_INFO 2u
#define OS_LOG_DBG  3u

/* The ring lives in .noinit: lines survive a crash/reset and are
 * flushed to SD by the next boot (main.c) or at clean shutdown. */
void os_log_init(void);
void os_log_clear(void);
void os_log(const char *tag, const char *fmt, ...);
void os_log_lvl(uint8_t level, const char *tag, const char *fmt, ...);
void os_log_set_level(uint8_t level);
uint8_t os_log_level(void);
/* Per-module (tag) override; 0xFF removes it. */
void os_log_set_module_level(const char *tag, uint8_t level);
uint8_t os_log_module_level(const char *tag); /* 0xFF = no override */
uint16_t os_log_count(void);
uint32_t os_log_seq_next(void);
uint32_t os_log_oldest_seq(void);
const char *os_log_line(uint16_t idx_from_oldest);
void os_log_dump_usb(void);
/* Write the retained ring to dir_clus/name with a build-id header
 * ("KOZO OS <hash> <date> reason=<reason> task=<task>"). Returns the
 * sd_create_file() result (0 on success). */
int os_log_flush_sd(uint32_t dir_clus, const char *name,
                    const char *reason, const char *task);
#else
#define os_log_init()       ((void)0)
#define os_log_clear()      ((void)0)
#define os_log(tag, ...)    ((void)0)
#define os_log_lvl(l, tag, ...) ((void)0)
#define os_log_set_level(l) ((void)0)
#define os_log_level()      (0u)
#define os_log_set_module_level(t, l) ((void)0)
#define os_log_module_level(t) (0xFFu)
#define os_log_count()      (0u)
#define os_log_seq_next()   (0u)
#define os_log_oldest_seq() (0u)
#define os_log_line(i)      ("")
#define os_log_dump_usb()   ((void)0)
#define os_log_flush_sd(d, n, r, t) (-1)
#endif

#endif /* LOG_H */
