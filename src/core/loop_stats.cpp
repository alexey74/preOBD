/*
 * loop_stats.cpp - see loop_stats.h
 */

#include "loop_stats.h"

static uint32_t s_passStartUs;
static uint32_t s_longestUs;
static uint32_t s_longestCommandUs;
static bool s_timing;       // s_passStartUs is the start of a pass to count
static bool s_command;      // that pass ran a command

void loopStatsTick(uint32_t nowUs) {
    if (s_timing) {
        const uint32_t us = nowUs - s_passStartUs;   // right across a micros() wrap
        uint32_t& longest = s_command ? s_longestCommandUs : s_longestUs;
        if (us > longest) longest = us;
    }
    s_passStartUs = nowUs;
    s_timing = true;
    s_command = false;
}

void loopStatsNoteCommand() { s_command = true; }

void loopStatsReset() {
    s_longestUs = 0;
    s_longestCommandUs = 0;
    s_timing = false;
}

uint32_t loopStatsLongestUs() { return s_longestUs; }
uint32_t loopStatsLongestCommandUs() { return s_longestCommandUs; }
