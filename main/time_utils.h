#ifndef TIME_UTILS_H
#define TIME_UTILS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t getTimestamp();

bool isTimeSynced();

bool getFormattedTime(char* buffer, size_t size, const char* format = "%Y-%m-%d %H:%M:%S");

void initTimeSystem(long timezone_offset_sec = 28800, const char* ntp_server = "pool.ntp.org");

void updateTimeSystem();

#ifdef __cplusplus
}
#endif

#endif
