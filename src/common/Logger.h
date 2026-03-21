#pragma once

#include <cstdio>
#include <ctime>
#include <cstdarg>
#include <string>

enum class LogLevel {
    DEBUG = 0,
    INFO  = 1,
    WARN  = 2,
    ERROR = 3,
};

inline LogLevel g_log_level = LogLevel::INFO;

inline const char *level_str(LogLevel lvl) {
    switch (lvl) {
        case LogLevel::DEBUG: return "\033[36mDEBUG\033[0m";
        case LogLevel::INFO:  return "\033[32mINFO \033[0m";
        case LogLevel::WARN:  return "\033[33mWARN \033[0m";
        case LogLevel::ERROR: return "\033[31mERROR\033[0m";
    }
    return "?????";
}

inline void log_print(LogLevel lvl, const char *tag, const char *fmt, ...) {
    if (lvl < g_log_level) return;

    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    char ts[32];
    strftime(ts, sizeof(ts), "%H:%M:%S", &t);

    FILE *out = (lvl >= LogLevel::WARN) ? stderr : stdout;
    fprintf(out, "[%s][%s][%s] ", ts, level_str(lvl), tag);

    va_list args;
    va_start(args, fmt);
    vfprintf(out, fmt, args);
    va_end(args);
    fprintf(out, "\n");
}

#define LOG_DEBUG(tag, fmt, ...) log_print(LogLevel::DEBUG, tag, fmt, ##__VA_ARGS__)
#define LOG_INFO(tag, fmt, ...)  log_print(LogLevel::INFO,  tag, fmt, ##__VA_ARGS__)
#define LOG_WARN(tag, fmt, ...)  log_print(LogLevel::WARN,  tag, fmt, ##__VA_ARGS__)
#define LOG_ERROR(tag, fmt, ...) log_print(LogLevel::ERROR, tag, fmt, ##__VA_ARGS__)
