/*
 * loop_stats.h - The longest loop() pass, for SYSTEM STATUS (#741)
 *
 * Two maxima, because a console reply on a slow port can hold loop() far
 * longer than anything else and would hide the normal figure: passes that ran
 * a console command (or finished a JSON IMPORT), and all the others.
 *
 * Both start over at each CONFIG/RUN switch: since boot, one SAVE would set
 * the figure for good, and resetting on read breaks with two clients reading.
 * The pass that made the switch isn't counted.
 *
 * No hardware here: loop() passes micros() in, so the native test can too.
 */

#ifndef LOOP_STATS_H
#define LOOP_STATS_H

#include <stdint.h>

// Top of loop(): the pass before this one ends here.
void loopStatsTick(uint32_t nowUs);

// The pass under way ran a console command.
void loopStatsNoteCommand();

// Start over, leaving out the pass under way. setMode() calls this.
void loopStatsReset();

uint32_t loopStatsLongestUs();          // passes that ran no command
uint32_t loopStatsLongestCommandUs();   // passes that did

#endif
