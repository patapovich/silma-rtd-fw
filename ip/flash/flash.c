// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash engine (spec/flash/README.md): read port, write window, program pieces, sector erase,
 * status polls, read-back. The allow list is the board's (flash_layout.h, generated from
 * hw/boards/<board>.conf and spec/flash/); nothing outside it is ever programmed or erased
 * (FL.ALLOW). Register order of the erase: the bench-proven ISP writer's (pcb800869/flash_fast,
 * `tools/flash` rules), from the MCU side; the program goes through the flash port as the stock
 * firmware's does (FL.PORT). code bank 6.
 *
 * FL.UPD (builds with the image's updater, SILMA_UPD: layout L1b release and DEBUG): flash_scope()
 * switches the allow list to the update scope of the image's updater (svc/svc_upd.c): erase,
 * program and read in the staging slots and the boot record log of the board's update layout
 * (upd_layout.h), reads also of the live image header's sector; the settings sectors are outside
 * that scope. The two key places, bank 0 and the live slot's code are in neither list (static
 * asserts below).
 *
 * FL.CODE: the module's code starts at its first global function: the static helpers follow
 * the globals (prototypes below), so the link map's first global of module flash is where the
 * engine's code begins (the emulator's never-write rule R1.FLASH reads the range from the map).
 */
#include <stddef.h>
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "lib/records.h"
#include "flash_layout.h"
#include "flash_pin.h"
#include "ip/flash/flash.h"
#include "ip/flash/flash_cmd.h"
#ifdef SILMA_UPD
#include "upd_layout.h"
#include "lib/upd_fmt.h"
#endif

/*
 * the allow list has the two settings sectors (spec/settings/README.md, sectors A and B)
 * and, on a board with a calibration table, its two (the same file, "Calibration sectors")
 */
#ifdef FLASH_CALIB_A_START
#define ALLOW_SECTORS 4u /* two settings and two calibration sectors */
/* FL.ALLOW: a condition that holds for every allowed sector */
#define FL_EACH(ok) \
	(ok(FLASH_ALLOW_0) && ok(FLASH_ALLOW_1) && ok(FLASH_ALLOW_2) && ok(FLASH_ALLOW_3))
#define FL_LISTED(s)                                                             \
	((s) == FLASH_ALLOW_0 || (s) == FLASH_ALLOW_1 || (s) == FLASH_ALLOW_2 || \
	 (s) == FLASH_ALLOW_3)
#else
#define ALLOW_SECTORS 2u /* as above */
#define FL_EACH(ok)   (ok(FLASH_ALLOW_0) && ok(FLASH_ALLOW_1))
#define FL_LISTED(s)  ((s) == FLASH_ALLOW_0 || (s) == FLASH_ALLOW_1)
#endif
STATIC_ASSERT(FLASH_ALLOW_COUNT == ALLOW_SECTORS, "flash.c checks every allowed sector");
/* the key sector and the image banks are never in the allow list (FL.ALLOW; spec/image.md BK6); a
 * board that keeps no keys (hw/boards/<board>.conf) has no such name
 */
#ifdef FLASH_HDCP_KEYS_START
#define FL_NO_KEY(a) ((a) != FLASH_HDCP_KEYS_START)
STATIC_ASSERT(FL_EACH(FL_NO_KEY), "the key sector is never writable");
#endif
#define FL_NO_CODE(a) ((a) - FLASH_IMAGE_START >= FLASH_IMAGE_SIZE)
STATIC_ASSERT(FL_EACH(FL_NO_CODE), "no code bank is writable");
#define FL_ALIGNED(a) ((a) % FLASH_SECTOR_BYTES == 0u)
STATIC_ASSERT(FL_EACH(FL_ALIGNED), "allowed sectors are sector aligned");
/* FL.HALF: the open window leaves the lower half protected: every sector written here is above it
 */
#define FL_ABOVE(a) ((a) / FLASH_GUARD_END != 0u)
STATIC_ASSERT(FL_EACH(FL_ABOVE), "the write window reaches every allowed sector");

/* the offset of an address inside its page / sector */
#define PAGE_OFFSET(a)   ((uint16_t)((a) & (FLASH_PAGE_BYTES - 1u)))
#define SECTOR_START(a)  ((a) & ~(uint32_t)(FLASH_SECTOR_BYTES - 1u))
#define SECTOR_OFFSET(a) ((uint16_t)((a) & (FLASH_SECTOR_BYTES - 1u)))

static bool XDATA win_open; /* the write window is open */
/* flash_program()'s source (volatile: reloaded, never an IRAM spill; main only, not reentrant) */
static const uint8_t XDATA *volatile XDATA prog_src;
static uint16_t XDATA prog_end;
static volatile uint32_t XDATA prog_addr;

/* 4 KB sectors: FLASH_SECTOR_BYTES = 1 << FL_SEC_SHIFT (asserted below) */
#define FL_SEC_SHIFT 12u
#define FL_SEC(a)    ((uint8_t)((a) >> FL_SEC_SHIFT))
STATIC_ASSERT(FLASH_SECTOR_BYTES - (1UL << FL_SEC_SHIFT) == 0u, "one sector size");

#ifdef SILMA_UPD
/* FL.UPD: the update scope in sector numbers (one byte: 4 KB sectors of a 1 MB part) */
#define FL_STA0 FL_SEC(UPDL_STAGE_A_START)
#define FL_STA1 FL_SEC(UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE - 1u)
#define FL_STB0 FL_SEC(UPDL_STAGE_B_START)
#define FL_STB1 FL_SEC(UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE - 1u)
#define FL_LOG0 FL_SEC(UPDL_LOG_START)
#define FL_LOG1 FL_SEC(UPDL_LOG_START + UPDL_LOG_SIZE - 1u)
#define FL_HDR  FL_SEC(UPDL_LIVE_START + UPD_HDR_AT)
/* is sector number k inside [lo, hi] (constants only: the asserts below) */
#define FL_IN(k, lo, hi) ((k) >= (lo) && (k) <= (hi))
/* the same for a variable k: one compare of its distance from lo (none always true at 0xFF) */
#define FL_INR(k, lo, hi) ((uint8_t)((k) - (lo)) <= (uint8_t)((hi) - (lo)))
#define FL_OUT_UPD(k) \
	(!FL_IN(k, FL_STA0, FL_STA1) && !FL_IN(k, FL_STB0, FL_STB1) && !FL_IN(k, FL_LOG0, FL_LOG1))
STATIC_ASSERT(FLASH_SECTOR_BYTES - UPDL_SECTOR == 0u, "one sector size in both tables");
/* neither key place, no settings sector, no sector of bank 0 or the live slot is in the scope */
#ifdef UPDL_KEYS_START
STATIC_ASSERT(FL_OUT_UPD(FL_SEC(UPDL_KEYS_START)) && FL_OUT_UPD(FL_SEC(UPDL_OLD_KEYS_START)) &&
		      FL_OUT_UPD(FL_SEC(FLASH_HDCP_KEYS_START)),
	      "no key place in the update scope");
#endif
STATIC_ASSERT(UPDL_STAGE_A_START / FLASH_GUARD_END != 0u &&
		      UPDL_STAGE_B_START / FLASH_GUARD_END != 0u &&
		      UPDL_LOG_START / FLASH_GUARD_END != 0u,
	      "the write window reaches every sector of the update scope");
#define FL_NO_UPD(a) FL_OUT_UPD(FL_SEC(a))
STATIC_ASSERT(FL_EACH(FL_NO_UPD), "no settings or calibration sector in the update scope");
STATIC_ASSERT(UPDL_LOADER_START + UPDL_LOADER_SIZE <= UPDL_LIVE_START &&
		      UPDL_LIVE_START + UPDL_LIVE_SIZE <= UPDL_STAGE_B_START &&
		      UPDL_LIVE_START + UPDL_LIVE_SIZE <= UPDL_LOG_START &&
		      UPDL_LIVE_START + UPDL_LIVE_SIZE <= UPDL_STAGE_A_START,
	      "bank 0 and the live slot lie below the update scope");
STATIC_ASSERT(UPDL_LIVE_START - UPDL_HOME_BANK * UPDL_BANK == 0u,
	      "the live header in the home bank");
STATIC_ASSERT(FL_OUT_UPD(FL_HDR), "the live header sector is read-only");
#ifdef UPDL_KEYS_START
/* cppcheck-suppress integerOverflow ; the difference of two sector numbers (bytes) fits an int */
STATIC_ASSERT(FL_HDR - FL_SEC(UPDL_KEYS_START) != 0u &&
		      FL_HDR - FL_SEC(UPDL_OLD_KEYS_START) != 0u &&
		      FL_HDR - FL_SEC(FLASH_HDCP_KEYS_START) != 0u,
	      "the live header sector is no key place");
#endif

static bool XDATA fl_upd; /* FL.UPD: the update scope is on (flash_scope()) */
#define FL_UPD fl_upd
/* sector number k is in the update scope (staging slots, log, the live header to read) */
#define FL_UPD_IN(k)                                                   \
	(FL_INR(k, FL_STA0, FL_STA1) || FL_INR(k, FL_STB0, FL_STB1) || \
	 FL_INR(k, FL_LOG0, FL_LOG1) || (k) == FL_HDR)
#else
/* no update scope: a board may have no places for one (FL_UPD false: the other two are never read)
 */
#define FL_UPD       false
#define FL_HDR       0u
#define FL_UPD_IN(k) ((k) == FL_HDR)
#endif
/* FL.UPD: in the update scope the live header's sector is read, never erased or programmed */
#define FL_RDONLY(a) (FL_UPD && FL_SEC(a) == FL_HDR)

/* the helpers, defined after the globals (FL.CODE) */
static uint8_t flash_cmd(uint8_t ctl, uint8_t op, bool wait);
static uint8_t flash_rdsr(uint8_t op);
static void flash_addr_set(uint32_t a);
static uint8_t flash_wrsr(uint8_t sr1);
static bool flash_allowed(uint32_t a, uint16_t n);
static void flash_port_at(uint32_t a);
static void flash_port_end(void);

void flash_read(uint32_t addr, uint8_t XDATA *dst, uint8_t n) BANKED
{
	/* FL.ALLOW for reads too, so never the key sector (gate_hdcpguard K5): refused = erased */
	if (!flash_allowed(addr, n)) {
		while (n-- != 0u)
			*dst++ = FL_ERASED;
		return;
	}
	flash_port_at(addr);
	while (n-- != 0u)
		*dst++ = reg_rd(MCU_FLASH_PORT_DATA_REG);
	flash_port_end();
}

uint8_t flash_verify(uint32_t addr, const uint8_t XDATA *src, uint8_t n) BANKED
{
	uint8_t r = E_OK;
	uint8_t want = FL_ERASED;

	if (!flash_allowed(addr, n)) /* FL.ALLOW for reads too (gate_hdcpguard K5) */
		return E_ARG;
	flash_port_at(addr);
	while (n-- != 0u) {
		if (src)
			want = *src++;
		if (reg_rd(MCU_FLASH_PORT_DATA_REG) != want)
			r = E_FLASH;
	}
	flash_port_end();
	return r;
}

#ifdef SILMA_UPD
void flash_scope(bool upd) BANKED
{
	fl_upd = upd;
}
#endif

uint8_t flash_open(void) BANKED
{
	if (win_open)
		return E_ORDER;
	/* /WP high: the status register takes a write (SRP0 = 1 on this board) */
	flash_wp_open();
	win_open = true;
	if (flash_wrsr(FLASH_UNLOCK_SR1) != E_OK) {
		flash_close();
		return E_FLASH;
	}
	return E_OK;
}

void flash_close(void) BANKED
{
	/* every step even after a failed one: the lock value, no write enable, /WP low */
	(void)flash_wrsr(FLASH_LOCK_SR1);
	(void)flash_cmd(FL_C_WRITE, MCU_FLASH_OPCODE_OP_WRDI, true);
	(void)flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR); /* FF60 back to a read type */
	flash_wp_close();
	win_open = false;
}

bool flash_busy(void) BANKED
{
	/* FL.PORT: FF6F is never read (the ISP engine is the host's) */
	if (reg_ftest(MCU_FLASH_CMD_GO) != 0u)
		return true;
	if ((flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR) & FL_SR1_WIP) != 0u)
		return true;
	return false;
}

#if SILMA_DEBUG /* the DEBUG boot export of svc_set (spec/flash/README.md FL.BP.READ) only */
uint8_t flash_status(bool sr2) BANKED
{
	return flash_rdsr(sr2 ? MCU_FLASH_OPCODE_OP_RDSR2 : MCU_FLASH_OPCODE_OP_RDSR);
}
#endif

uint8_t flash_program(uint32_t addr, const uint8_t XDATA *src, uint8_t n) BANKED
{
	uint8_t i;

	prog_addr = addr; /* both kept in XDATA across the calls below: no SDCC spill bytes in IRAM
			   */
	prog_src = src;
	if (!src || n == 0u || n > FLASH_PIECE_BYTES)
		return E_ARG;
	/* the page end, one term per statement (no spill bytes) */
	prog_end = PAGE_OFFSET(prog_addr);
	prog_end += n;
	if (prog_end > FLASH_PAGE_BYTES || !flash_allowed(prog_addr, n) || FL_RDONLY(prog_addr))
		return E_ARG;
	if (!win_open || flash_busy())
		return E_ORDER;
	/*
	 * FL.PORT: the port program of the stock firmware, never the ISP engine of FF6F / FF70 /
	 * FF71 (m3-3q 2026-12-16: that engine started from the running MCU wrote nothing and
	 * stopped the MCU). Program opcode, write enable as the port's pre-opcode: FF63 = 06h with
	 * the FF60 type at 4, the state of the stock firmware's writes (its last instruction was
	 * the unlock status write; here the type is set again without the go bit, nothing starts),
	 * port on at the address, one write per byte: each is its own program and the MCU stands
	 * still until it ends (FL.STALL; the factory runtime program routine).
	 */
	reg_wr_byte(MCU_FLASH_PROG_OP, MCU_FLASH_PROG_OP_OP_PAGE_PROGRAM);
	reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_WREN);
	reg_fwr_name(MCU_FLASH_CMD_TYPE, MCU_FLASH_CMD_TYPE_EWSR_WRITE);
	flash_port_at(prog_addr);
	for (i = 0u; i < n; i++)
		reg_wr(MCU_FLASH_PORT_DATA_REG, prog_src[i]);
	flash_port_end();
	reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_EWSR);
	return E_OK;
}

uint8_t flash_erase(uint32_t addr) BANKED
{
	if (SECTOR_OFFSET(addr) != 0u || !flash_allowed(addr, FLASH_SECTOR_BYTES) ||
	    FL_RDONLY(addr))
		return E_ARG;
	if (!win_open || flash_busy())
		return E_ORDER;
	if (flash_cmd(FL_C_WRITE, MCU_FLASH_OPCODE_OP_WREN, true) != E_OK)
		return E_FLASH;
	flash_addr_set(addr);
	/* the go bit stays set while the sector erases: flash_busy() polls it (FL.STALL, FL.DOG) */
	return flash_cmd(FL_C_ERASE, MCU_FLASH_OPCODE_OP_SECTOR_ERASE, false);
}

/* start a common instruction; with @wait, poll its go bit until it clears */
static uint8_t flash_cmd(uint8_t ctl, uint8_t op, bool wait)
{
	uint8_t i;

	reg_wr(MCU_FLASH_CMD_REG, ctl);
	reg_wr(MCU_FLASH_OPCODE_REG, op);
	reg_wr(MCU_FLASH_CMD_REG, (uint8_t)(ctl | MCU_FLASH_CMD_GO_START));
	if (!wait)
		return E_OK;
	for (i = 0u; i < FL_CMD_POLLS; i++)
		if (reg_ftest(MCU_FLASH_CMD_GO) == 0u)
			return E_OK;
	return E_FLASH;
}

/* one status register (RDSR @op): the byte, or 0xFF when the instruction did not finish */
static uint8_t flash_rdsr(uint8_t op)
{
	if (flash_cmd(FL_C_RDSR, op, true) != E_OK)
		return REG_FIELDS_ON;
	return reg_rd(MCU_FLASH_RDATA_REG);
}

static void flash_addr_set(uint32_t a)
{
	reg_wr(MCU_FLASH_ADDR_HI_REG, HI8_24(a));
	reg_wr(MCU_FLASH_ADDR_MID_REG, HI8((uint16_t)a));
	reg_wr(MCU_FLASH_ADDR_LO_REG, LO8(a));
}

/*
 * Volatile status write (EWSR pre-opcode 50h, never a WREN: FL.WINDOW), read back. FL.SR2: status 2
 * goes back as the part has it, its one-time bits with it, only CMP = 0; a part that did not take
 * the two bytes gets status 1 alone. Ends on a read type (the port program takes its pre-opcode
 * from FF63 while the type is 100)
 */
static uint8_t flash_wrsr(uint8_t sr1)
{
	uint8_t i;
	uint8_t ctl = FL_C_WRSR_V;
	uint8_t sr2 = flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR2);

	if (sr2 == REG_FIELDS_ON) /* not read: what would go back into it is not known */
		return E_FLASH;
	sr2 &= (uint8_t)~FL_SR2_CMP;
	for (;;) {
		reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_EWSR);
		reg_wr(MCU_FLASH_ADDR_HI_REG, sr1);
		reg_wr(MCU_FLASH_ADDR_MID_REG, sr2);
		if (flash_cmd(ctl, MCU_FLASH_OPCODE_OP_WRSR, true) != E_OK)
			return E_FLASH;
		for (i = 0u; i < FL_OPEN_POLLS; i++)
			if ((flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR) & FL_SR1_WIP) == 0u)
				break;
		if (((flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR) ^ sr1) & (FL_SR1_CHECK | FL_SR1_WIP)) ==
		    0u)
			break;
		if (ctl == FL_C_WRSR_1)
			return E_FLASH;
		ctl = FL_C_WRSR_1;
	}
	if (((flash_rdsr(MCU_FLASH_OPCODE_OP_RDSR2) ^ sr2) & FL_SR2_CHECK) != 0u)
		return E_FLASH;
	return E_OK;
}

/* [a, a + n) lies inside one allowed sector (FL.ALLOW) */
static bool flash_allowed(uint32_t a, uint16_t n)
{
	uint32_t s = SECTOR_START(a);

	/* if-form returns: a returned compare costs an IRAM bit (SDCC spill bit) */
	if (n == 0u || (uint32_t)SECTOR_OFFSET(a) + n > FLASH_SECTOR_BYTES)
		return false;
	/* cppcheck-suppress knownConditionTrueFalse ; FL_UPD is false without SILMA_UPD */
	/* FL.UPD: the update scope alone (one compare per range: no call, a leaf) */
	if (FL_UPD) {
		if (FL_UPD_IN(FL_SEC(s)))
			return true;
		return false;
	}
	if (FL_LISTED(s))
		return true;
	return false;
}

/* the read port at @a (the factory order: port on, then the address) */
static void flash_port_at(uint32_t a)
{
	reg_wr_byte(MCU_FLASH_PORT_CTRL,
		    MCU_FLASH_PORT_CTRL_FLASH_PORT_EN_ON | MCU_FLASH_PORT_CTRL_B1_ON);
	reg_wr(MCU_FLASH_PORT_ADDR_HI_REG, HI8_24(a));
	reg_wr(MCU_FLASH_PORT_ADDR_MID_REG, HI8((uint16_t)a));
	reg_wr(MCU_FLASH_PORT_ADDR_LO_REG, LO8(a));
}

static void flash_port_end(void)
{
	reg_wr_byte(MCU_FLASH_PORT_CTRL, MCU_FLASH_PORT_CTRL_B1_ON);
}
