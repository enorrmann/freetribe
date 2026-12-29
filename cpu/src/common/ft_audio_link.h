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
 * @file    ft_audio_link.h
 *
 * @brief   Memory shared by CPU and DSP to exchange audio.
 *
 * Structures are in DSP memory. CPU accesses them through the Host DMA Port,
 * which moves 16 bits at a time. Counters are 16 bits, so they are never seen
 * half updated.
 */

#ifndef FT_AUDIO_LINK_H
#define FT_AUDIO_LINK_H

/*----- Includes -----------------------------------------------------*/

#include <stdint.h>

/*----- Macros -------------------------------------------------------*/

#define AUDIO_LINK_MAGIC 0x4c41
#define AUDIO_LINK_VERSION 1

// Host DMA Port only transfers multiples of its FIFO (BF52x HRM, chapter 8).
#define HOST_PORT_BURST 32

// Frames in each ring, a power of 2. 10.7 ms at 48 kHz.
#define AUDIO_LINK_FRAMES 512
#define AUDIO_LINK_CHANNELS 2

// Smallest number of frames which fills a burst.
#define AUDIO_LINK_BURST_FRAMES                                                \
    (HOST_PORT_BURST / (AUDIO_LINK_CHANNELS * sizeof(int32_t)))

#define AUDIO_LINK_PLAY (1 << 0)
#define AUDIO_LINK_CAPTURE (1 << 1)

/*----- Typedefs -----------------------------------------------------*/

/// Written by DSP. Counters are in frames, except blocks, and wrap at 65536.
typedef struct {
    uint16_t magic;
    uint16_t version;
    uint16_t frames;        ///< Length of rings.
    uint16_t blocks;        ///< Audio blocks processed.
    uint16_t play_read;     ///< Frames taken from play ring.
    uint16_t capture_write; ///< Frames put in capture ring.
    uint16_t underruns;     ///< Blocks without enough frames to play.
    uint16_t reserved;
    uint32_t play_address;    ///< Ring of interleaved 32 bit samples.
    uint32_t capture_address; ///< Ring of interleaved 32 bit samples.
    uint32_t control_address; ///< Location of `t_audio_link_control`.
    uint32_t reserved_2;
} t_audio_link_status;

/// Written by CPU.
typedef struct {
    uint16_t flags;
    uint16_t play_write; ///< Frames put in play ring.
    uint16_t reserved[14];
} t_audio_link_control;

// Both must be a single burst. DSP compiler does not have _Static_assert.
typedef char t_audio_link_status_size
    [sizeof(t_audio_link_status) == HOST_PORT_BURST ? 1 : -1];
typedef char t_audio_link_control_size
    [sizeof(t_audio_link_control) == HOST_PORT_BURST ? 1 : -1];

#endif

/*----- End of file --------------------------------------------------*/
