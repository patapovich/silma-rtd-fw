// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The chip's own trims of the USB-C port (DP build only, seq/typec_trim.tsv): the chip maker
 * calibrates the CC comparator references, the CC terminations, the BMC thresholds and swing, the
 * VBUS converter's reference and scale and the AUX pair's pull resistors per chip and keeps the
 * result in the efuse. The step table typec_setup writes fixed values, the factory firmware's for a
 * chip without trims (none for the pull resistors: their reset value stays); here the efuse values
 * follow when the chip carries them (the bench board's chip does).
 *
 * Read only: the program enable is written 0 by the same read-modify-writes as the boot read of
 * ip/edp/edp_phy.c (rule M1A.EFUSE.PROG), the lock code and the data bytes are never written
 * (M1A.EFUSE.LOCK, M1A.EFUSE.ADDR). Context: main only, main area.
 */
#include "ip/typec/typec_trim.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h"

/*
 * Read done: wait >= 10 us after the start, then poll up to one kernel tick (1 ms), the same as
 * the boot read of the drive byte (seq/dptx_init.tsv).
 */
#define TRIM_WAIT_US 10u                             /* the boot read's wait */
#define TRIM_POLLS   (K_TICK_US / HAL_DELAY_STEP_US) /* poll-count */

/* the data window of the first read, efuse 0xA6-0xB5 in order */
enum trim_cc_byte {
	CC_RP12K_1,
	CC_RP12K_2,
	CC_RP36K_1, /* above the code: the VBUS converter's reference */
	CC_RP36K_2, /* above the code: not 0 = the chip carries trims */
	CC_RP4K7_1,
	CC_RP4K7_2,
	CC_RD_1,
	CC_RD_2,
	CC_VREF0_1,
	CC_VREF1_1,
	CC_VREF2_1,
	CC_VREF3_1,
	CC_VREF0_2,
	CC_VREF1_2,
	CC_VREF2_2,
	CC_VREF3_2,
};

/* the data window of the second read, efuse 0xB6-0xBF in order */
enum trim_bmc_byte {
	BMC_RX_SNK,
	BMC_RX_SRC,
	BMC_OTHER, /* not used by the factory firmware */
	BMC_SWING,
	ADC_SLOPE_HI, /* the VBUS converter's slope and offset: vbus_level() */
	ADC_SLOPE_LO,
	ADC_OFFSET,
	VBUS_CMP,
	BMC_FREE, /* not used by the factory firmware */
	AUX_PULL,
};

/* the three bits above a 5-bit termination code, and their way to the converter's field */
#define TRIM_HIGH_BITS ((uint8_t)~TYPEC_CC_PIN1_RP_36K_TRIM_RP36K_CODE_CC1_MASK)
#define ADC_REF_SHIFT                                     \
	(TYPEC_CC_PIN1_RP_36K_TRIM_RP36K_CODE_CC1_WIDTH - \
	 TYPEC_ADC_LDO_REG_VREF_ADC_LDO_SHIFT) /* field-move */
/* the comparator's trim: the bits the factory firmware replaces */
#define VBUS_CMP_MASK 0x3Fu

/*
 * The VBUS level in the chip's own scale: slope and offset from the efuse, the
 * offset in units of 12 mV, one sign bit and seven bits of size. Reckoned in 16 bits, with the
 * slope in eighths (at most one code, 23 mV, from the exact result).
 */
#define VBUS_ON_MV    3800ul
#define VBUS_ON_U     ((uint16_t)(VBUS_ON_MV / VBUS_UNIT_MV)) /* units of 12 mV */
#define SLOPE_SH      3u                                      /* eighths */
#define SLOPE_ROUND   (1u << (SLOPE_SH - 1u))                 /* half of an eighth */
#define VBUS_SCALE_SH (VBUS_SCALE >> SLOPE_SH)                /* scale in eighths */
#define OFFSET_MINUS  0x80u
/*
 * The chip's own 3.8 V is believed only this near the nominal code (about 20 %): a wrong byte
 * could else put the level above 5 V, and no cable would ever attach
 */
#define VBUS_ON_MIN 129u
#define VBUS_ON_MAX 193u

uint8_t XDATA typec_vbus_on;

/* one byte of the data window */
static uint8_t win(uint8_t i)
{
	return reg_rd(SYS_EFUSE_DATA_REG + i);
}

/* start a read of 16 bytes; program never */
static void trim_start(void)
{
	reg_upd(SYS_EFUSE_CTRL_REG,
		SYS_EFUSE_CTRL_PGM_MASK | SYS_EFUSE_CTRL_RD_MASK | SYS_EFUSE_CTRL_RDSEL_MASK,
		SYS_EFUSE_CTRL_PGM_OFF | SYS_EFUSE_CTRL_RD_START | SYS_EFUSE_CTRL_RDSEL_BYTES16);
}

/* wait for the read's end; 1 = the window holds the 16 bytes, 0 = no done within 1 ms */
static uint8_t trim_done(void)
{
	uint8_t i;

	hal_delay_us(TRIM_WAIT_US);
	for (i = 0u; i < TRIM_POLLS; i++) {
		if ((reg_rd(SYS_EFUSE_CTRL_REG) & SYS_EFUSE_CTRL_RD_MASK) == 0u)
			return 1u;
		hal_delay_us(HAL_DELAY_STEP_US);
	}
	return 0u;
}

/* the register of each byte of the first window, in the window's order (enum trim_cc_byte) */
static const uint16_t CODE trim_cc_reg[] = {
	TYPEC_CC_PIN1_RP_12K_TRIM_REG, TYPEC_CC_PIN2_RP_12K_TRIM_REG, TYPEC_CC_PIN1_RP_36K_TRIM_REG,
	TYPEC_CC_PIN2_RP_36K_TRIM_REG, TYPEC_CC_PIN1_RP_4K7_TRIM_REG, TYPEC_CC_PIN2_RP_4K7_TRIM_REG,
	TYPEC_CC_PIN1_RD_TRIM_REG,     TYPEC_CC_PIN2_RD_TRIM_REG,     TYPEC_CC_PIN1_VREF0_REG,
	TYPEC_CC_PIN1_VREF1_REG,       TYPEC_CC_PIN1_VREF2_REG,       TYPEC_CC_PIN1_VREF3_REG,
	TYPEC_CC_PIN2_VREF0_REG,       TYPEC_CC_PIN2_VREF1_REG,       TYPEC_CC_PIN2_VREF2_REG,
	TYPEC_CC_PIN2_VREF3_REG,
};

/*
 * the CC trims and the VBUS converter's reference from the first window: the termination codes have
 * five bits each (all eight registers alike), the comparator references the whole byte
 */
static void trim_cc(void)
{
	uint8_t i;
	uint8_t v;

	for (i = 0u; i < ARRAY_LEN(trim_cc_reg); i++) {
		v = win(i);
		if (i < CC_VREF0_1)
			v &= TYPEC_CC_PIN1_RP_36K_TRIM_RP36K_CODE_CC1_MASK;
		reg_wr(trim_cc_reg[i], v);
	}
	reg_upd(TYPEC_ADC_LDO_REG, TYPEC_ADC_LDO_REG_VREF_ADC_LDO_MASK,
		(uint8_t)(win(CC_RP36K_1) & TRIM_HIGH_BITS) >> ADC_REF_SHIFT);
}

/* the BMC, VBUS comparator and AUX pull resistor trims from the second window */
static void trim_bmc(void)
{
	reg_wr(TYPEC_BMC_RX_SNK_LEVEL_REG, win(BMC_RX_SNK));
	reg_wr(TYPEC_BMC_RX_SRC_LEVEL_REG, win(BMC_RX_SRC));
	reg_upd(TYPEC_BMC_TX_DRIVE_REG, TYPEC_BMC_TX_DRIVE_VSWING_MASK, win(BMC_SWING));
	reg_upd(TYPEC_VBUS_CMP_REG, VBUS_CMP_MASK, win(VBUS_CMP));
	reg_wr(SYS_AUXPULL_TRIM_REG, win(AUX_PULL));
}

/* the VBUS level in the chip's scale from the second window */
static void vbus_level(void)
{
	uint8_t offset = win(ADC_OFFSET);
	uint16_t slope = (uint16_t)((uint16_t)win(ADC_SLOPE_HI) << 8) | win(ADC_SLOPE_LO);
	uint16_t u;

	slope = (uint16_t)(slope + SLOPE_ROUND) >> SLOPE_SH;
	if (slope == 0u) /* no scale */
		return;
	if ((offset & OFFSET_MINUS) != 0u)
		u = (uint16_t)(VBUS_ON_U - OFFSET_MINUS) + offset; /* less the sign bit */
	else
		u = VBUS_ON_U - offset;
	u = (uint16_t)(u * VBUS_SCALE_SH) / slope;
	if (u >= VBUS_ON_MIN && u <= VBUS_ON_MAX)
		typec_vbus_on = (uint8_t)u;
}

void typec_trim(void)
{
	typec_vbus_on = VBUS_NOM_CODE(VBUS_ON_MV);
	/* efuse clock on, address type 1, the CC trims' start address */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_RUN);
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE1);
	reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_CC_TRIM);
	trim_start();
	if (trim_done() != 0u && (win(CC_RP36K_2) & TRIM_HIGH_BITS) != 0u) {
		trim_cc();
		reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_BMC_TRIM);
		trim_start();
		if (trim_done() != 0u) {
			trim_bmc();
			vbus_level();
		}
	}
	/* address type 0, efuse clock off */
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE0);
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_STOP);
}
