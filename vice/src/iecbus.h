
/*! \file iecbus.h
 *
 *  \brief IEC bus handling.
 *
 *  \author Andreas Boose <viceteam@t-online.de>
 */

/*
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

#ifndef VICE_IECBUS_H
#define VICE_IECBUS_H

#include "types.h"

#define IECBUS_NUM 16

#define IECBUS_STATUS_TRUEDRIVE      0
#define IECBUS_STATUS_DRIVETYPE      1
#define IECBUS_STATUS_IECDEVICE      2
#define IECBUS_STATUS_TRAPDEVICE     3

/*!
 *
 */
enum {
    IECBUS_DEVICE_READ_DATA  = 0x01,
    IECBUS_DEVICE_READ_CLK   = 0x04,
    IECBUS_DEVICE_READ_ATN   = 0x80,

    IECBUS_DEVICE_ATNA       = 0x10,

    IECBUS_DEVICE_WRITE_CLK  = 0x40,
    IECBUS_DEVICE_WRITE_DATA = 0x80
};

typedef struct iecbus_s {
    /*!
     * the drive output ports as described by the
     * IECBUS_DEVICE_WRITE_... macros
     */
    uint8_t drv_bus[IECBUS_NUM];

    /*! the drive output ports as seen by the drive */
    uint8_t drv_data[IECBUS_NUM];

    /*!
     * the drive input ports, as seen by the drive
     * and also by the IECBUS_DEVICE_READ_... macros
     */
    uint8_t drv_port;

    /*!
     * the computer output ports as described by the
     * IECBUS_DEVICE_WRITE_... macros
    */
    uint8_t cpu_bus;

    /*! the computer output ports as seen by the computer */
    uint8_t cpu_port;

    /*! \todo document */
    uint8_t iec_fast_1541;
} iecbus_t;

extern iecbus_t iecbus;

iecbus_t *iecbus_drive_port(void);

void iecbus_init(void);
void iecbus_cpu_undump(uint8_t data);
void iecbus_status_set(unsigned int type, unsigned int unit, unsigned int enable);

extern uint8_t (*iecbus_callback_read)(CLOCK);
extern void (*iecbus_callback_write)(uint8_t, CLOCK);

uint8_t iecbus_device_read(void);
int iecbus_device_write(unsigned int unit, uint8_t data);

extern void (*iecbus_update_ports)(void);

/* Bit n: a drive, an IEC device, a virtual device or a printer of VICE is on
   device number n. */
uint64_t iecbus_numbers_in_use(void);

/* ------------------------------------------------------------------------- */

/* Meatloaf on the bus, for meatloaf-bridge.c only. Lines are ML_LINE_* of
   ml_vice_api.h. */

/* Use the callbacks that know of Meatloaf, or go back to the usual ones. Off
   also releases what Meatloaf pulls. */
void iecbus_meatloaf_enable(int on);
/* What Meatloaf pulls from now on. Run the drives up to now before. */
void iecbus_meatloaf_pulls(uint8_t pulls);
/* The lines that are low now. */
uint8_t iecbus_lines(void);
/* Called after each write of the computer while Meatloaf is on. atn: the
   computer changed its ATN. */
extern void (*iecbus_computer_wrote)(CLOCK clock, int atn);

#endif
