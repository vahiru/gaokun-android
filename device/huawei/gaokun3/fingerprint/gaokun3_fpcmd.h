/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _GAOKUN3_FPCMD_H
#define _GAOKUN3_FPCMD_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
typedef __u32 gaokun3_fpcmd_u32;
typedef __u8 gaokun3_fpcmd_u8;
typedef __aligned_u64 gaokun3_fpcmd_u64;
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint32_t gaokun3_fpcmd_u32;
typedef uint8_t gaokun3_fpcmd_u8;
typedef uint64_t gaokun3_fpcmd_u64;
#endif

#define GAOKUN3_FPCMD_IOC_MAGIC 'G'

struct gaokun3_fpcmd_capture {
	gaokun3_fpcmd_u32 image_bytes;
	gaokun3_fpcmd_u32 reserved;
	gaokun3_fpcmd_u64 user_ptr;
};

#define GAOKUN3_FPCMD_IOC_LOAD \
	_IO(GAOKUN3_FPCMD_IOC_MAGIC, 0x00)
#define GAOKUN3_FPCMD_IOC_UNLOAD \
	_IO(GAOKUN3_FPCMD_IOC_MAGIC, 0x01)
#define GAOKUN3_FPCMD_IOC_INIT \
	_IO(GAOKUN3_FPCMD_IOC_MAGIC, 0x02)
#define GAOKUN3_FPCMD_IOC_PROBE \
	_IO(GAOKUN3_FPCMD_IOC_MAGIC, 0x03)
#define GAOKUN3_FPCMD_IOC_WAKE \
	_IO(GAOKUN3_FPCMD_IOC_MAGIC, 0x04)
#define GAOKUN3_FPCMD_IOC_CAPTURE \
	_IOWR(GAOKUN3_FPCMD_IOC_MAGIC, 0x05, struct gaokun3_fpcmd_capture)
#define GAOKUN3_FPCMD_IOC_GET_FINGER_STATUS \
	_IOR(GAOKUN3_FPCMD_IOC_MAGIC, 0x06, gaokun3_fpcmd_u8)

/*
 * Sensor variant, chosen by user space from the board straps (TLMM GPIO61/62,
 * as the ACPI _HID of \_SB.SPBA does: 0/1 FocalTech FTE7001, 1/0 Goodix
 * GDIX5125). Set before INIT; FocalTech is the default.
 *
 * Goodix: GET_FINGER_STATUS reports physical finger presence (it reads to 0
 * after lift-off). CAPTURE requires image_bytes =
 * GAOKUN3_FPCMD_GOODIX_WIDTH * GAOKUN3_FPCMD_GOODIX_HEIGHT * 2 and fills it
 * with little-endian 12-bit samples, row major, unencrypted.
 */
#define GAOKUN3_FPCMD_SENSOR_FOCALTECH	0
#define GAOKUN3_FPCMD_SENSOR_GOODIX	1
#define GAOKUN3_FPCMD_GOODIX_WIDTH	36
#define GAOKUN3_FPCMD_GOODIX_HEIGHT	160

#define GAOKUN3_FPCMD_IOC_SET_SENSOR \
	_IOW(GAOKUN3_FPCMD_IOC_MAGIC, 0x07, gaokun3_fpcmd_u32)

/*
 * Goodix finger reports. ARM_FDT has the MCU report the next finger-down
 * (FDT_DOWN, against the no-finger readings) or lift-off (FDT_UP, against the
 * finger seen by the last finger-down report or GET_FINGER_STATUS; -EINVAL
 * if none). It returns 1 if a report already came while arming (READ_FDT
 * then returns it, without the line rising for it), else 0. While a packet
 * is pending the MCU holds TLMM GPIO181 (the GpioInt of ACPI \_SB.SPBA)
 * high, and it falls once the packet is read. READ_FDT reads one: FDT_DOWN
 * or FDT_UP for a report, FDT_NONE if nothing was pending or the packet
 * (then discarded) was no report. The MCU drops a report it makes while the
 * system is suspended, so the driver arms it again after resume, until a
 * report, any other command or ARM_FDT with FDT_NONE (no MCU command; for a
 * wait that ends without a report). FocalTech has no finger reports:
 * -EOPNOTSUPP.
 */
#define GAOKUN3_FPCMD_FDT_NONE	0
#define GAOKUN3_FPCMD_FDT_DOWN	1
#define GAOKUN3_FPCMD_FDT_UP	2

#define GAOKUN3_FPCMD_IOC_ARM_FDT \
	_IOW(GAOKUN3_FPCMD_IOC_MAGIC, 0x08, gaokun3_fpcmd_u32)
#define GAOKUN3_FPCMD_IOC_READ_FDT \
	_IOR(GAOKUN3_FPCMD_IOC_MAGIC, 0x09, gaokun3_fpcmd_u8)

#endif
