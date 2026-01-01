// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The chip's own trims of the USB-C port (DP build only, spec/seq/typec_trim.tsv): the chip maker
 * calibrates the CC comparator references, the CC terminations, the BMC thresholds and swing, the
 * VBUS converter's reference and the AUX pair's pull resistors per chip and keeps the result in the
 * efuse. The step table typec_setup writes fixed values, the factory firmware's for a chip without
 * trims (none for the pull resistors: their reset value stays); here the efuse values follow when
 * the chip carries them (the bench board's chip does).
 *
 * Read only: the program enable is written 0 by the same read-modify-writes as the boot read of
 * ip/edp/edp_phy.c (rule M1A.EFUSE.PROG), the lock code and the data bytes are never written
 * (M1A.EFUSE.LOCK, M1A.EFUSE.ADDR). Context: main only, the code bank of ip/typec/typec.c.
 */
#include "ip/typec/typec_trim.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h"

/*
 * Read done: wait >= 10 us after the start, then poll up to one kernel tick (1 ms), the same as
 * the boot read of the drive byte (spec/seq/dptx_init.tsv).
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
	ADC_SLOPE_HI, /* the VBUS converter's slope and offset: not used (OF-M4-A0) */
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

/* the CC trims and the VBUS converter's reference from the first window */
static void trim_cc(void)
{
	reg_wr(TYPEC_CC_PIN1_RP_12K_TRIM_REG,
	       win(CC_RP12K_1) & TYPEC_CC_PIN1_RP_12K_TRIM_RP12K_CODE_CC1_MASK);
	reg_wr(TYPEC_CC_PIN2_RP_12K_TRIM_REG,
	       win(CC_RP12K_2) & TYPEC_CC_PIN2_RP_12K_TRIM_RP12K_CODE_CC2_MASK);
	reg_wr(TYPEC_CC_PIN1_RP_36K_TRIM_REG,
	       win(CC_RP36K_1) & TYPEC_CC_PIN1_RP_36K_TRIM_RP36K_CODE_CC1_MASK);
	reg_wr(TYPEC_CC_PIN2_RP_36K_TRIM_REG,
	       win(CC_RP36K_2) & TYPEC_CC_PIN2_RP_36K_TRIM_RP36K_CODE_CC2_MASK);
	reg_wr(TYPEC_CC_PIN1_RP_4K7_TRIM_REG,
	       win(CC_RP4K7_1) & TYPEC_CC_PIN1_RP_4K7_TRIM_RP4P7K_CODE_CC1_MASK);
	reg_wr(TYPEC_CC_PIN2_RP_4K7_TRIM_REG,
	       win(CC_RP4K7_2) & TYPEC_CC_PIN2_RP_4K7_TRIM_RP4P7K_CODE_CC2_MASK);
	reg_wr(TYPEC_CC_PIN1_RD_TRIM_REG, win(CC_RD_1) & TYPEC_CC_PIN1_RD_TRIM_RD_CODE_CC1_MASK);
	reg_wr(TYPEC_CC_PIN2_RD_TRIM_REG, win(CC_RD_2) & TYPEC_CC_PIN2_RD_TRIM_RD_CODE_CC2_MASK);
	reg_wr(TYPEC_CC_PIN1_VREF0_REG, win(CC_VREF0_1));
	reg_wr(TYPEC_CC_PIN1_VREF1_REG, win(CC_VREF1_1));
	reg_wr(TYPEC_CC_PIN1_VREF2_REG, win(CC_VREF2_1));
	reg_wr(TYPEC_CC_PIN1_VREF3_REG, win(CC_VREF3_1));
	reg_wr(TYPEC_CC_PIN2_VREF0_REG, win(CC_VREF0_2));
	reg_wr(TYPEC_CC_PIN2_VREF1_REG, win(CC_VREF1_2));
	reg_wr(TYPEC_CC_PIN2_VREF2_REG, win(CC_VREF2_2));
	reg_wr(TYPEC_CC_PIN2_VREF3_REG, win(CC_VREF3_2));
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

void typec_trim(void)
{
	/* efuse clock on, address type 1, the CC trims' start address */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_RUN);
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE1);
	reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_CC_TRIM);
	trim_start();
	if (trim_done() != 0u && (win(CC_RP36K_2) & TRIM_HIGH_BITS) != 0u) {
		trim_cc();
		reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_BMC_TRIM);
		trim_start();
		if (trim_done() != 0u)
			trim_bmc();
	}
	/* address type 0, efuse clock off */
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE0);
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_STOP);
}
