/*----------------------------------------------------------------------

                     This file is part of Freetribe

                https://github.com/bangcorrupt/freetribe

                                License

                   GNU AFFERO GENERAL PUBLIC LICENSE
                      Version 3, 19 November 2007

                           AGPL-3.0-or-later

 Freetribe is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
                  (at your option) any later version.

     Freetribe is distributed in the hope that it will be useful,
      but WITHOUT ANY WARRANTY; without even the implied warranty
        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
          See the GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
 along with this program. If not, see <https://www.gnu.org/licenses/>.

                       Copyright bangcorrupt 2023

----------------------------------------------------------------------*/

/**
 * @file    per_sport.h
 *
 * @brief   Public API for BF523 SPORT peripheral driver.
 */

#ifndef PER_SPORT_H
#define PER_SPORT_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include "types.h"
#include <stdbool.h>
#include <stdint.h>

/*----- Macros -------------------------------------------------------*/

#define DSP_CHANNEL_COUNT 2
#define DSP_BLOCK_SIZE 16
#define DSP_BUFFER_SIZE (DSP_BLOCK_SIZE * DSP_CHANNEL_COUNT)
#define DSP_WORD_SIZE 4

/*----- Typedefs -----------------------------------------------------*/

/// Audio interrupt statistics. Periods are in core clock cycles.
typedef struct {
    uint32_t blocks;     ///< Blocks received.
    uint32_t overruns;   ///< Blocks not processed in time.
    uint32_t slips;      ///< Interrupts lost.
    uint32_t period;     ///< Last period.
    uint32_t period_min; ///< Shortest period.
    uint32_t period_max; ///< Longest period.
} t_sport_stats;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void sport0_init(void);
bool sport0_block_received(void);
void sport0_block_start(void);
void sport0_block_processed(void);
bool sport0_overrun(void);

fract32 *sport0_get_rx_buffer(void);
fract32 *sport0_get_tx_buffer(void);

uint64_t sport0_period(void);
void sport0_get_stats(t_sport_stats *stats);
void sport0_reset_stats(void);

#ifdef __cplusplus
}
#endif
#endif /* PER_SPORT_H */

/*----- End of file --------------------------------------------------*/
