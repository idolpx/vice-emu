/*
 * meatloaf-bridge.h - Meatloaf as a library on the serial bus.
 *
 * Written by
 *  Jaime Idolpx <jaime@idolpx.com>
 *
 * This file is part of VICE, the Versatile Commodore Emulator.
 * See README for copyright notice.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 *  02111-1307  USA.
 *
 */

#ifndef VICE_MEATLOAF_BRIDGE_H
#define VICE_MEATLOAF_BRIDGE_H

#include "types.h"

struct cia_context_s;

int meatloaf_resources_init(void);
int meatloaf_cmdline_options_init(void);

/* When the machine is ready. Switches Meatloaf on if the settings say so.
   The FLAG input of this CIA is on the SRQ line of the serial bus. */
void meatloaf_init(struct cia_context_s *cia);
void meatloaf_shutdown(void);

/* Nonzero while Meatloaf is on and running. */
int meatloaf_enabled(void);

/* The functions below do nothing while Meatloaf is off. */

/* Run Meatloaf to this cycle, before anything else on the bus gets there. */
void meatloaf_run_to(CLOCK clk);

/* VICE's clock was set to new_clk: by a reset, or from a snapshot. Before
   anything uses the bus at the new time. */
void meatloaf_clock_jump(CLOCK new_clk);

/* The computer is being reset, after meatloaf_clock_jump(). Starts Meatloaf
   again and holds RESET for a while. If it was Meatloaf that pulled RESET it
   does neither and returns nonzero: then all devices on the bus are reset. */
int meatloaf_reset(void);

/* Before a snapshot is read: what Meatloaf pulls is not part of it. */
void meatloaf_snapshot_start(void);

/* Drops all pulls and starts Meatloaf as after power-on. */
void meatloaf_restart(void);

/* The computer may have another clock rate now, such as from PAL to NTSC. */
void meatloaf_clock_rate_changed(void);

#endif
