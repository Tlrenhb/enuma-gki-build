// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (C) 2010 - 2018 Novatek, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * Novatek NT36523 SPI touchscreen driver.
 *
 * Minimal Linux 6.6 port of the 4.19 enuma vendor driver
 * (drivers/input/touchscreen/nt36523/{nt36xxx.c,nt36xxx.h,
 * nt36xxx_fw_update.c,nt36xxx_mem_map.h}).
 *
 * Protocol facts, all taken from the vendor sources:
 *  - One command byte per transfer: bit 7 selects write (1) or read (0).
 *  - The register file is addressed by a 64 byte "index": writing
 *    {0xFF, addr >> 15, addr >> 7} makes the following transfers use
 *    addr & 0x7F as their index byte.
 *  - A read has one dummy byte of latency: the transfer is len + 1 bytes long
 *    and the payload of the first index byte is returned in rx[2].
 *  - The controller has no flash. Firmware is programmed into SRAM by the
 *    host after every power cycle and after a display reset, using the
 *    "phase 2" host download protocol (bootloader reset, BLD CRC registers,
 *    SRAM paging, boot ready handshake). The BLD/firmware CRC path is the one
 *    this chip uses (hw_crc == 2 in NT36523_hw_info).
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/spi/spi.h>

#include <asm/unaligned.h>

#define NVT_TS_NAME			"NVTCapacitiveTouchScreen"
#define NVT_SPI_NAME			"NVT-ts"
#define NVT_OF_COMPATIBLE		"novatek,NVT-ts-spi"

/* NT36523 register map (nt36xxx_mem_map.h: NT36523_memory_map) */
#define NVT_EVENT_BUF_ADDR		0x2FE00
#define NVT_BOOT_RDY_ADDR		0x3F10D
#define NVT_TX_AUTO_COPY_EN_ADDR	0x3F7E8
#define NVT_SPI_DMA_TX_INFO_ADDR	0x3F7F1
#define NVT_G_ILM_CHECKSUM_ADDR		0x3F100
#define NVT_G_DLM_CHECKSUM_ADDR		0x3F104
#define NVT_ILM_LENGTH_ADDR		0x3F118
#define NVT_ILM_DES_ADDR		0x3F128
#define NVT_DLM_DES_ADDR		0x3F12C
#define NVT_DLM_LENGTH_ADDR		0x3F130
#define NVT_BLD_CRC_EN_ADDR		0x3F30E

/* chip identification and reset commands */
#define NVT_CHIP_VER_TRIM_ADDR		0x3F004
#define NVT_CHIP_VER_TRIM_OLD_ADDR	0x1F64E
#define NVT_ENG_RST_ADDR		0x7FFF80
#define NVT_DEFAULT_SWRST_N8_ADDR	0x03F0FE

/* event map, offsets inside the event buffer page */
#define NVT_EVENT_HOST_CMD		0x50
#define NVT_EVENT_RESET_COMPLETE	0x60
#define NVT_EVENT_FWINFO			0x78
#define NVT_EVENT_PROJECTID		0x9A

/* host commands (nt36xxx.c: nvt_ts_suspend()) */
#define NVT_HOST_CMD_DEEP_SLEEP		0x11
#define NVT_HOST_CMD_FW_CRC_ENABLE	0xAE

/* touch packet: 10 slots of 6 bytes plus checksum (nt36xxx.c: nvt_ts_work_func) */
#define NVT_POINT_DATA_LEN		65
#define NVT_POINT_DATA_CHECKSUM_LEN	65
#define NVT_TOUCH_SLOT_COUNT		10
#define NVT_TOUCH_START			1
#define NVT_TOUCH_STRIDE		6
#define NVT_TOUCH_FORCE_NUM		1000
#define NVT_TOUCH_MAJOR_MAX		255

/* transfer sizes (nt36xxx.h) */
#define NVT_TRANSFER_LEN		(63 * 1024)
#define NVT_MAX_READ_LEN		2048
#define NVT_DUMMY_BYTES			1
#define NVT_SPI_RW_RETRIES		5

/* firmware image layout (nt36xxx_fw_update.c) */
#define NVT_FLASH_SECTOR_SIZE		4096
#define NVT_FLASH_END_FLAG_LEN		3
#define NVT_FW_DOWNLOAD_RETRIES		3

/* reset state machine reported through EVENT_MAP_RESET_COMPLETE */
#define NVT_RESET_STATE_INIT		0xA0
#define NVT_RESET_STATE_REK		0xA1
#define NVT_RESET_STATE_MAX		0xAF

struct nvt_bin_entry {
	u32 bin_addr;
	u32 sram_addr;
	u32 size;
	u32 crc;
};

struct nvt_ts_data {
	struct spi_device *spi;
	struct input_dev *input;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *irq_gpio;
	int irq;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pinctrl_active;
	struct pinctrl_state *pinctrl_suspend;
	struct mutex lock;	/* serialises register sequences and PM */
	struct mutex xbuf_lock;	/* protects xbuf/rbuf during one transfer */
	u8 *xbuf;
	u8 *rbuf;
	const char *fw_name;
	u32 swrst_n8_addr;
	u32 spi_rd_fast_addr;
	u16 abs_x_max;
	u16 abs_y_max;
	u8 fw_ver;
	bool cascade;
	bool suspended;
	char phys[32];
};

/*
 * Low level SPI access. nvt_xbuf_transfer() expects ts->xbuf to be filled and
 * ts->xbuf_lock to be held; the helpers below take the lock themselves.
 */
static int nvt_xbuf_transfer(struct nvt_ts_data *ts, size_t len, bool read)
{
	struct spi_message msg;
	struct spi_transfer xfer;
	int ret = -EIO;
	int retry;

	for (retry = 0; retry < NVT_SPI_RW_RETRIES; retry++) {
		memset(&xfer, 0, sizeof(xfer));
		xfer.tx_buf = ts->xbuf;
		xfer.rx_buf = read ? ts->rbuf : NULL;
		xfer.len = len;

		spi_message_init(&msg);
		spi_message_add_tail(&xfer, &msg);

		ret = spi_sync(ts->spi, &msg);
		if (!ret)
			return 0;
	}

	dev_err_ratelimited(&ts->spi->dev, "SPI transfer of %zu bytes failed: %d\n",
			    len, ret);
	return -EIO;
}

/*
 * Vendor semantics: buf[0] is the index byte, it is ORed with 0x80 and the
 * whole buffer is clocked out as one transfer.
 */
static int nvt_spi_write(struct nvt_ts_data *ts, const u8 *buf, size_t len)
{
	int ret;

	if (len < 1 || len > NVT_TRANSFER_LEN + 1)
		return -EINVAL;

	mutex_lock(&ts->xbuf_lock);
	memcpy(ts->xbuf, buf, len);
	ts->xbuf[0] |= 0x80;
	ret = nvt_xbuf_transfer(ts, len, false);
	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

/*
 * Vendor semantics: buf[0] is the index byte (bit 7 cleared), len - 1 payload
 * bytes are returned in buf[1..len - 1]. The extra dummy byte accounts for the
 * one byte pipeline delay of the controller.
 */
static int nvt_spi_read(struct nvt_ts_data *ts, u8 *buf, size_t len)
{
	int ret;

	if (len < 2 || len > NVT_MAX_READ_LEN - NVT_DUMMY_BYTES)
		return -EINVAL;

	mutex_lock(&ts->xbuf_lock);
	memset(ts->xbuf, 0, len + NVT_DUMMY_BYTES);
	memcpy(ts->xbuf, buf, len);
	ts->xbuf[0] &= 0x7F;
	ret = nvt_xbuf_transfer(ts, len + NVT_DUMMY_BYTES, true);
	if (!ret)
		memcpy(buf + 1, ts->rbuf + 2, len - 1);
	mutex_unlock(&ts->xbuf_lock);

	return ret;
}

static int nvt_set_page(struct nvt_ts_data *ts, u32 addr)
{
	u8 buf[3];

	buf[0] = 0xFF;
	buf[1] = (addr >> 15) & 0xFF;
	buf[2] = (addr >> 7) & 0xFF;

	return nvt_spi_write(ts, buf, sizeof(buf));
}

static int nvt_write_addr(struct nvt_ts_data *ts, u32 addr, u8 data)
{
	u8 buf[2];
	int ret;

	ret = nvt_set_page(ts, addr);
	if (ret)
		return ret;

	buf[0] = addr & 0x7F;
	buf[1] = data;

	return nvt_spi_write(ts, buf, sizeof(buf));
}

/*
 * Read len bytes from addr. @buf must hold len + 1 bytes: buf[0] receives the
 * index byte, the payload is returned in buf[1..len], so @buf can be passed to
 * nvt_spi_write() directly to write the value back.
 */
static int nvt_read_addr(struct nvt_ts_data *ts, u32 addr, u8 *buf, size_t len)
{
	int ret;

	ret = nvt_set_page(ts, addr);
	if (ret)
		return ret;

	memset(buf, 0, len + 1);
	buf[0] = addr & 0x7F;

	return nvt_spi_read(ts, buf, len + 1);
}

/*
 * Host download / reset commands, nt36xxx.c.
 */
static int nvt_eng_reset(struct nvt_ts_data *ts)
{
	int ret;

	ret = nvt_write_addr(ts, NVT_ENG_RST_ADDR, 0x5A);
	if (ret)
		return ret;

	mdelay(1);	/* tMCU_Idle2TP_REX_Hi */

	return 0;
}

static int nvt_bootloader_reset(struct nvt_ts_data *ts)
{
	int ret;

	ret = nvt_write_addr(ts, ts->swrst_n8_addr, 0x69);
	if (ret)
		return ret;

	mdelay(5);	/* tBRST2FR */

	if (ts->spi_rd_fast_addr) {
		ret = nvt_write_addr(ts, ts->spi_rd_fast_addr, 0x00);
		if (ret)
			return ret;
	}

	return 0;
}

static int nvt_check_fw_reset_state(struct nvt_ts_data *ts, u8 check_state)
{
	struct device *dev = &ts->spi->dev;
	unsigned int retry_max = check_state == NVT_RESET_STATE_INIT ? 10 : 50;
	unsigned int retry;
	u8 buf[6];
	int ret;

	ret = nvt_set_page(ts, NVT_EVENT_BUF_ADDR | NVT_EVENT_RESET_COMPLETE);
	if (ret)
		return ret;

	for (retry = 0; retry <= retry_max; retry++) {
		buf[0] = NVT_EVENT_RESET_COMPLETE;
		memset(buf + 1, 0, sizeof(buf) - 1);
		ret = nvt_spi_read(ts, buf, sizeof(buf));
		if (ret)
			return ret;

		if (buf[1] >= check_state && buf[1] <= NVT_RESET_STATE_MAX)
			return 0;

		usleep_range(10000, 11000);
	}

	dev_err(dev, "reset state 0x%02x not reached (last 0x%02x)\n",
		check_state, buf[1]);

	return -ETIMEDOUT;
}

static int nvt_get_fw_info(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	u8 info[39];
	u8 pid[4];
	unsigned int retry;
	int ret;

	for (retry = 0; retry < 3; retry++) {
		ret = nvt_read_addr(ts, NVT_EVENT_BUF_ADDR | NVT_EVENT_FWINFO,
				    info, 38);
		if (ret)
			return ret;

		/* fw version and its bitwise complement must add up to 0xFF */
		if ((u8)(info[1] + info[2]) == 0xFF)
			break;

		dev_err(dev, "broken firmware info: fw_ver 0x%02x, ~fw_ver 0x%02x\n",
			info[1], info[2]);
	}

	if (retry == 3)
		return -EIO;

	ts->fw_ver = info[1];
	ts->abs_x_max = (info[5] << 8) | info[6];
	ts->abs_y_max = (info[7] << 8) | info[8];

	if (!ts->abs_x_max || !ts->abs_y_max) {
		dev_err(dev, "firmware reports invalid panel size %ux%u\n",
			ts->abs_x_max, ts->abs_y_max);
		return -EINVAL;
	}

	dev_info(dev, "firmware 0x%02x, panel %ux%u, %u x %u sensor nodes\n",
		 ts->fw_ver, ts->abs_x_max, ts->abs_y_max, info[3], info[4]);

	ret = nvt_read_addr(ts, NVT_EVENT_BUF_ADDR | NVT_EVENT_PROJECTID, pid, 3);
	if (ret)
		return ret;

	dev_info(dev, "project id 0x%04x\n", (pid[2] << 8) | pid[1]);

	return 0;
}

static int nvt_check_chip_id(struct nvt_ts_data *ts, u32 trim_addr)
{
	struct device *dev = &ts->spi->dev;
	u8 buf[7];
	int ret;
	int retry;

	for (retry = 0; retry < 5; retry++) {
		ret = nvt_bootloader_reset(ts);
		if (ret)
			return ret;

		ret = nvt_set_page(ts, trim_addr);
		if (ret)
			return ret;

		memset(buf, 0, sizeof(buf));
		buf[0] = trim_addr & 0x7F;
		ret = nvt_spi_read(ts, buf, sizeof(buf));
		if (ret)
			return ret;

		/*
		 * trim_id_table[] in nt36xxx_mem_map.h: the NT36523 reports
		 * 0x23 0x65 0x03 in bytes 3..5 of the trim id.
		 */
		if (buf[4] == 0x23 && buf[5] == 0x65 && buf[6] == 0x03) {
			dev_info(dev, "Novatek NT36523 identified\n");
			return 0;
		}

		dev_dbg(dev, "trim id %6ph\n", buf + 1);
		usleep_range(10000, 11000);
	}

	return -ENODEV;
}

/*
 * Firmware host download, nt36xxx_fw_update.c.
 */
static int nvt_fw_check_image(struct nvt_ts_data *ts,
			      const struct firmware *fw, u32 *write_size)
{
	struct device *dev = &ts->spi->dev;
	u32 sectors = fw->size / NVT_FLASH_SECTOR_SIZE;
	u32 i;

	for (i = sectors; i > 0; i--) {
		const u8 *flag = fw->data + i * NVT_FLASH_SECTOR_SIZE -
				 NVT_FLASH_END_FLAG_LEN;

		if (!memcmp(flag, "NVT", NVT_FLASH_END_FLAG_LEN) ||
		    !memcmp(flag, "MOD", NVT_FLASH_END_FLAG_LEN)) {
			*write_size = i * NVT_FLASH_SECTOR_SIZE;
			break;
		}
	}

	if (!i) {
		dev_err(dev, "firmware end flag \"NVT\"/\"MOD\" not found\n");
		return -EINVAL;
	}

	if (*write_size < 2 * NVT_FLASH_SECTOR_SIZE) {
		dev_err(dev, "firmware image too small\n");
		return -EINVAL;
	}

	/* the version sector sits in the last 4 KiB of the written range */
	if ((u8)(fw->data[*write_size - NVT_FLASH_SECTOR_SIZE] +
		  fw->data[*write_size - NVT_FLASH_SECTOR_SIZE + 1]) != 0xFF) {
		dev_err(dev, "firmware version bytes 0x%02x/0x%02x do not match\n",
			fw->data[*write_size - NVT_FLASH_SECTOR_SIZE],
			fw->data[*write_size - NVT_FLASH_SECTOR_SIZE + 1]);
		return -ENOEXEC;
	}

	return 0;
}

static int nvt_fw_parse(struct nvt_ts_data *ts, const struct firmware *fw,
			struct nvt_bin_entry **entries, unsigned int *n_entries)
{
	struct device *dev = &ts->spi->dev;
	struct nvt_bin_entry *map;
	unsigned int info_sec_num = 0, ovly_sec_num = 0, partitions, list;
	bool header_found = false;
	u32 header_end, pos;
	int ret = -EINVAL;

	if (fw->size < 0x40) {
		dev_err(dev, "firmware image too small (%zu bytes)\n", fw->size);
		return -EINVAL;
	}

	header_end = get_unaligned_le32(fw->data);
	if (header_end < 0x40 || header_end > fw->size) {
		dev_err(dev, "invalid firmware header size 0x%x\n", header_end);
		return -EINVAL;
	}

	/* A cascaded image carries a second header in the upper half. */
	ts->cascade = !!(fw->data[0x20] & 0x02);

	for (pos = 0x30; pos < (ts->cascade ? header_end / 2 : header_end);
	     pos += 0x10)
		info_sec_num++;

	if (ts->cascade)
		info_sec_num++;

	if (fw->data[0x28] & 0x10)
		ovly_sec_num = fw->data[0x28] & 0x0F;

	partitions = 2 + ovly_sec_num + info_sec_num;
	if (partitions > 64) {
		dev_err(dev, "implausible partition count %u\n", partitions);
		return -EINVAL;
	}

	map = kcalloc(partitions, sizeof(*map), GFP_KERNEL);
	if (!map)
		return -ENOMEM;

	for (list = 0; list < partitions; list++) {
		struct nvt_bin_entry *e = &map[list];

		if (list < 2) {
			/* ILM (0) and DLM (1): BIN addr, SRAM addr, size, crc */
			e->bin_addr = get_unaligned_le32(fw->data + list * 12);
			e->sram_addr = get_unaligned_le32(fw->data + 4 + list * 12);
			e->size = get_unaligned_le32(fw->data + 8 + list * 12);
			e->crc = get_unaligned_le32(fw->data + 0x18 + list * 4);
			continue;
		}

		if (list < 2 + info_sec_num) {
			/*
			 * Info sections start at 0x30. Once the header section
			 * is found, the remaining entries come from the second
			 * (cascade) header at header_end - 0x10.
			 */
			if (header_found && ts->cascade)
				pos = header_end - 0x10;
			else
				pos = 0x30 + 0x10 * (list - 2);
		} else {
			/* Overlay sections follow the DLM image. */
			pos = map[1].bin_addr + 0x10 * (list - 2 - info_sec_num);
		}

		if (pos + 0x10 > fw->size) {
			dev_err(dev, "section %u header out of range\n", list);
			goto out_free;
		}

		e->sram_addr = get_unaligned_le32(fw->data + pos);
		e->size = get_unaligned_le32(fw->data + pos + 4);
		e->bin_addr = get_unaligned_le32(fw->data + pos + 8);
		e->crc = get_unaligned_le32(fw->data + pos + 12);

		if (e->bin_addr < header_end && e->size)
			header_found = true;
	}

	for (list = 0; list < partitions; list++) {
		if ((u64)map[list].bin_addr + map[list].size > fw->size) {
			dev_err(dev, "section %u exceeds the firmware image\n",
				list);
			goto out_free;
		}
	}

	dev_dbg(dev, "%u firmware sections, cascaded image: %d\n",
		partitions, ts->cascade);

	*entries = map;
	*n_entries = partitions;
	return 0;

out_free:
	kfree(map);
	return ret;
}

/*
 * Write one section into SRAM. The vendor adds one byte to the payload for the
 * leading index byte, so a section of size N clocks out N + 1 bytes.
 */
static int nvt_write_sram(struct nvt_ts_data *ts, const struct firmware *fw,
			  const struct nvt_bin_entry *e)
{
	u32 sram_addr = e->sram_addr;
	u32 bin_addr = e->bin_addr;
	u32 remaining = e->size + 1;
	int ret;

	while (remaining) {
		u32 chunk = min_t(u32, remaining, NVT_TRANSFER_LEN);
		u32 avail = bin_addr < fw->size ? fw->size - bin_addr : 0;
		u32 copy = min(chunk, avail);

		ret = nvt_set_page(ts, sram_addr);
		if (ret)
			return ret;

		mutex_lock(&ts->xbuf_lock);
		ts->xbuf[0] = (sram_addr & 0x7F) | 0x80;
		memcpy(ts->xbuf + 1, fw->data + bin_addr, copy);
		/*
		 * Only the very last chunk can run past the image end; pad
		 * with zeros instead of reading beyond the firmware buffer.
		 */
		if (copy < chunk)
			memset(ts->xbuf + 1 + copy, 0, chunk - copy);
		ret = nvt_xbuf_transfer(ts, chunk + 1, false);
		mutex_unlock(&ts->xbuf_lock);

		if (ret)
			return ret;

		sram_addr += chunk;
		bin_addr += chunk;
		remaining -= chunk;
	}

	return 0;
}

static int nvt_write_firmware(struct nvt_ts_data *ts, const struct firmware *fw,
			      const struct nvt_bin_entry *map, unsigned int n)
{
	unsigned int i;
	int ret;

	for (i = 0; i < n; i++) {
		if (!map[i].size)
			continue;

		ret = nvt_write_sram(ts, fw, &map[i]);
		if (ret) {
			dev_err(&ts->spi->dev,
				"failed to write section %u (SRAM 0x%06x): %d\n",
				i, map[i].sram_addr, ret);
			return ret;
		}
	}

	return 0;
}

static int nvt_set_bld_crc_bank(struct nvt_ts_data *ts, u32 des_addr,
				u32 sram_addr, u32 length_addr, u32 size,
				u32 checksum_addr, u32 crc)
{
	u8 buf[5];
	int ret;

	ret = nvt_set_page(ts, des_addr);
	if (ret)
		return ret;

	buf[0] = des_addr & 0x7F;
	buf[1] = sram_addr & 0xFF;
	buf[2] = (sram_addr >> 8) & 0xFF;
	buf[3] = (sram_addr >> 16) & 0xFF;
	ret = nvt_spi_write(ts, buf, 4);
	if (ret)
		return ret;

	buf[0] = length_addr & 0x7F;
	buf[1] = size & 0xFF;
	buf[2] = (size >> 8) & 0xFF;
	buf[3] = (size >> 16) & 0x01;
	ret = nvt_spi_write(ts, buf, 4);	/* NT36523: hw_crc == 2 */
	if (ret)
		return ret;

	buf[0] = checksum_addr & 0x7F;
	buf[1] = crc & 0xFF;
	buf[2] = (crc >> 8) & 0xFF;
	buf[3] = (crc >> 16) & 0xFF;
	buf[4] = (crc >> 24) & 0xFF;

	return nvt_spi_write(ts, buf, sizeof(buf));
}

static int nvt_set_bld_hw_crc(struct nvt_ts_data *ts,
			      const struct nvt_bin_entry *map)
{
	int ret;

	ret = nvt_set_bld_crc_bank(ts, NVT_ILM_DES_ADDR, map[0].sram_addr,
				   NVT_ILM_LENGTH_ADDR, map[0].size,
				   NVT_G_ILM_CHECKSUM_ADDR, map[0].crc);
	if (ret)
		return ret;

	return nvt_set_bld_crc_bank(ts, NVT_DLM_DES_ADDR, map[1].sram_addr,
				    NVT_DLM_LENGTH_ADDR, map[1].size,
				    NVT_G_DLM_CHECKSUM_ADDR, map[1].crc);
}

static int nvt_bld_crc_enable(struct nvt_ts_data *ts)
{
	u8 buf[2];
	int ret;

	ret = nvt_read_addr(ts, NVT_BLD_CRC_EN_ADDR, buf, 1);
	if (ret)
		return ret;

	/* buf[0] is the index byte again, set the enable bit and write back */
	buf[1] |= 0x01 << 7;

	return nvt_spi_write(ts, buf, sizeof(buf));
}

static int nvt_fw_crc_enable(struct nvt_ts_data *ts)
{
	u8 buf[2];
	int ret;

	ret = nvt_set_page(ts, NVT_EVENT_BUF_ADDR);
	if (ret)
		return ret;

	/* clear the reset complete status ... */
	buf[0] = NVT_EVENT_RESET_COMPLETE;
	buf[1] = 0x00;
	ret = nvt_spi_write(ts, buf, sizeof(buf));
	if (ret)
		return ret;

	/* ... and enable the firmware CRC handshake */
	buf[0] = NVT_EVENT_HOST_CMD;
	buf[1] = NVT_HOST_CMD_FW_CRC_ENABLE;

	return nvt_spi_write(ts, buf, sizeof(buf));
}

static int nvt_boot_ready(struct nvt_ts_data *ts)
{
	int ret;

	ret = nvt_write_addr(ts, NVT_BOOT_RDY_ADDR, 1);
	if (ret)
		return ret;

	mdelay(5);

	return 0;
}

static int nvt_tx_auto_copy_mode(struct nvt_ts_data *ts)
{
	return nvt_write_addr(ts, NVT_TX_AUTO_COPY_EN_ADDR, 0x69);
}

static int nvt_check_spi_dma_tx_info(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	u8 buf[2];
	int ret;
	int i;

	for (i = 0; i < 200; i++) {
		ret = nvt_read_addr(ts, NVT_SPI_DMA_TX_INFO_ADDR, buf, 1);
		if (ret)
			return ret;

		if (!buf[1])
			return 0;

		usleep_range(1000, 2000);
	}

	dev_err(dev, "SPI DMA TX did not complete\n");

	return -ETIMEDOUT;
}

static int nvt_fw_download_once(struct nvt_ts_data *ts,
				const struct firmware *fw,
				const struct nvt_bin_entry *map, unsigned int n)
{
	bool cascade = ts->cascade;
	int ret;

	ret = nvt_bootloader_reset(ts);
	if (ret)
		return ret;

	ret = nvt_set_bld_hw_crc(ts, map);
	if (ret)
		return ret;

	if (cascade) {
		ret = nvt_tx_auto_copy_mode(ts);
		if (ret)
			return ret;
	}

	ret = nvt_write_firmware(ts, fw, map, n);
	if (ret)
		return ret;

	if (cascade) {
		ret = nvt_check_spi_dma_tx_info(ts);
		if (ret)
			return ret;
	}

	ret = nvt_bld_crc_enable(ts);
	if (ret)
		return ret;

	ret = nvt_fw_crc_enable(ts);
	if (ret)
		return ret;

	ret = nvt_boot_ready(ts);
	if (ret)
		return ret;

	return nvt_check_fw_reset_state(ts, NVT_RESET_STATE_INIT);
}

static int nvt_fw_download(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	struct nvt_bin_entry *map = NULL;
	const struct firmware *fw;
	unsigned int n_entries;
	u32 write_size = 0;
	int ret;
	int retry;

	ret = request_firmware(&fw, ts->fw_name, dev);
	if (ret) {
		dev_err(dev, "request_firmware(%s) failed: %d\n",
			ts->fw_name, ret);
		return ret;
	}

	ret = nvt_fw_check_image(ts, fw, &write_size);
	if (ret)
		goto out_release;

	ret = nvt_fw_parse(ts, fw, &map, &n_entries);
	if (ret)
		goto out_release;

	for (retry = 0; retry < NVT_FW_DOWNLOAD_RETRIES; retry++) {
		ret = nvt_fw_download_once(ts, fw, map, n_entries);
		if (!ret) {
			dev_info(dev, "firmware %s downloaded (%u bytes)\n",
				 ts->fw_name, write_size);
			break;
		}

		dev_err(dev, "firmware download attempt %d/%d failed: %d\n",
			retry + 1, NVT_FW_DOWNLOAD_RETRIES, ret);
	}

	kfree(map);
out_release:
	release_firmware(fw);

	return ret;
}

/*
 * Touch reporting, nt36xxx.c: nvt_ts_work_func().
 */
static bool nvt_all_same(const u8 *buf, unsigned int len, u8 value)
{
	unsigned int i;

	for (i = 0; i < len; i++)
		if (buf[i] != value)
			return false;

	return true;
}

static bool nvt_point_data_checksum_ok(const u8 *data)
{
	u8 checksum = 0;
	int i;

	for (i = 1; i < NVT_POINT_DATA_CHECKSUM_LEN; i++)
		checksum += data[i];

	return (u8)(~checksum + 1) == data[NVT_POINT_DATA_CHECKSUM_LEN];
}

static void nvt_release_touches(struct nvt_ts_data *ts)
{
	int i;

	for (i = 0; i < NVT_TOUCH_SLOT_COUNT; i++) {
		input_mt_slot(ts->input, i);
		input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, 0);
		input_report_abs(ts->input, ABS_MT_PRESSURE, 0);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}

	input_report_key(ts->input, BTN_TOUCH, 0);
	input_sync(ts->input);
}

static irqreturn_t nvt_ts_irq_handler(int irq, void *data)
{
	struct nvt_ts_data *ts = data;
	struct device *dev = &ts->spi->dev;
	u8 point_data[NVT_POINT_DATA_LEN + 2];
	bool pressed[NVT_TOUCH_SLOT_COUNT] = {false};
	unsigned int i, fingers = 0;
	int ret;

	mutex_lock(&ts->lock);
	if (ts->suspended)
		goto out;

	/* Index 0 of the event buffer page holds the current touch packet. */
	memset(point_data, 0, sizeof(point_data));
	ret = nvt_read_addr(ts, NVT_EVENT_BUF_ADDR, point_data,
			    NVT_POINT_DATA_LEN);
	if (ret) {
		dev_err_ratelimited(dev, "failed to read touch packet: %d\n", ret);
		goto out;
	}

	/* 0x77 pattern: firmware handshake, not a touch packet. */
	if (nvt_all_same(&point_data[1], 6, 0x77))
		goto out;

	/*
	 * 0xFD/0xFE pattern: firmware crash marker. Reloading the firmware from
	 * the interrupt handler is not part of this port, so the packet is
	 * dropped and reported instead of being interpreted as coordinates.
	 */
	if (nvt_all_same(&point_data[1], 6, 0xFD) ||
	    nvt_all_same(&point_data[1], 6, 0xFE)) {
		dev_warn_ratelimited(dev, "firmware crash marker 0x%02x\n",
				     point_data[1]);
		goto out;
	}

	if (!nvt_point_data_checksum_ok(point_data)) {
		dev_err_ratelimited(dev, "touch packet checksum mismatch\n");
		goto out;
	}

	for (i = 0; i < NVT_TOUCH_SLOT_COUNT; i++) {
		unsigned int pos = NVT_TOUCH_START + NVT_TOUCH_STRIDE * i;
		u8 id = point_data[pos] >> 3;
		u8 status = point_data[pos] & 0x07;
		unsigned int x, y, w, p;

		if (id == 0 || id > NVT_TOUCH_SLOT_COUNT)
			continue;
		if (status != 0x01 && status != 0x02)	/* enter / move */
			continue;

		x = (point_data[pos + 1] << 4) | (point_data[pos + 3] >> 4);
		y = (point_data[pos + 2] << 4) | (point_data[pos + 3] & 0x0F);
		if (x > ts->abs_x_max || y > ts->abs_y_max)
			continue;

		w = point_data[pos + 4];
		if (!w)
			w = 1;

		p = point_data[pos + 5];
		if (i < 2)
			p |= point_data[63 + i] << 8;
		if (p > NVT_TOUCH_FORCE_NUM)
			p = NVT_TOUCH_FORCE_NUM;
		if (!p)
			p = 1;

		pressed[id - 1] = true;
		input_mt_slot(ts->input, id - 1);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
		input_report_abs(ts->input, ABS_MT_POSITION_X, x);
		input_report_abs(ts->input, ABS_MT_POSITION_Y, y);
		input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, w);
		input_report_abs(ts->input, ABS_MT_PRESSURE, p);
		fingers++;
	}

	for (i = 0; i < NVT_TOUCH_SLOT_COUNT; i++) {
		if (pressed[i])
			continue;

		input_mt_slot(ts->input, i);
		input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, 0);
		input_report_abs(ts->input, ABS_MT_PRESSURE, 0);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}

	input_report_key(ts->input, BTN_TOUCH, fingers > 0);
	input_sync(ts->input);

out:
	mutex_unlock(&ts->lock);

	return IRQ_HANDLED;
}

static int nvt_input_setup(struct nvt_ts_data *ts)
{
	struct input_dev *input;
	int ret;

	input = devm_input_allocate_device(&ts->spi->dev);
	if (!input)
		return -ENOMEM;

	input->name = NVT_TS_NAME;
	snprintf(ts->phys, sizeof(ts->phys), "input/ts");
	input->phys = ts->phys;
	input->id.bustype = BUS_SPI;

	input_set_capability(input, EV_KEY, BTN_TOUCH);
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, ts->abs_x_max - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, ts->abs_y_max - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, NVT_TOUCH_MAJOR_MAX,
			     0, 0);
	input_set_abs_params(input, ABS_MT_PRESSURE, 0, NVT_TOUCH_FORCE_NUM, 0, 0);
	__set_bit(INPUT_PROP_DIRECT, input->propbit);

	ret = input_mt_init_slots(input, NVT_TOUCH_SLOT_COUNT, INPUT_MT_DIRECT);
	if (ret) {
		dev_err(&ts->spi->dev, "failed to init MT slots: %d\n", ret);
		return ret;
	}

	ret = input_register_device(input);
	if (ret) {
		dev_err(&ts->spi->dev, "failed to register input device: %d\n",
			ret);
		return ret;
	}

	ts->input = input;

	return 0;
}

static const char *nvt_fw_name_from_dt(struct device_node *np)
{
	struct device_node *child;
	const char *name;

	if (!of_property_read_string(np, "novatek,fw-name", &name))
		return name;

	/* The vendor DTS names the firmware inside novatek,cfg_<n> children. */
	for_each_child_of_node(np, child) {
		if (!of_property_read_string(child, "novatek,fw-name", &name)) {
			of_node_put(child);
			return name;
		}
	}

	return NULL;
}

static int nvt_parse_dt(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	struct device_node *np = dev->of_node;
	int ret;

	ts->swrst_n8_addr = NVT_DEFAULT_SWRST_N8_ADDR;
	ret = of_property_read_u32(np, "novatek,swrst-n8-addr",
				   &ts->swrst_n8_addr);
	if (ret && ret != -EINVAL)
		return ret;

	ret = of_property_read_u32(np, "novatek,spi-rd-fast-addr",
				   &ts->spi_rd_fast_addr);
	if (ret && ret != -EINVAL)
		return ret;

	ts->fw_name = nvt_fw_name_from_dt(np);
	if (!ts->fw_name) {
		dev_err(dev, "no firmware name, the NT36523 has no flash and needs \"novatek,fw-name\"\n");
		return -EINVAL;
	}

	dev_info(dev, "firmware %s, swrst-n8 0x%06x, spi-rd-fast 0x%06x\n",
		 ts->fw_name, ts->swrst_n8_addr, ts->spi_rd_fast_addr);

	return 0;
}

static int nvt_gpio_init(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	int ret;

	/* Reset is active-low (DTS GPIO_ACTIVE_LOW): request it asserted
	 * (logical 1 = physical low), matching vendor GPIOF_OUT_INIT_LOW.
	 */
	ts->reset_gpio = devm_gpiod_get_optional(dev, "novatek,reset",
						 GPIOD_OUT_HIGH);
	if (IS_ERR(ts->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->reset_gpio),
				     "failed to get reset gpio\n");

	if (ts->spi->irq > 0) {
		ts->irq = ts->spi->irq;
		return 0;
	}

	ts->irq_gpio = devm_gpiod_get_optional(dev, "novatek,irq", GPIOD_IN);
	if (IS_ERR(ts->irq_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->irq_gpio),
				     "failed to get irq gpio\n");

	if (!ts->irq_gpio) {
		dev_err(dev, "no interrupt: needs spi interrupts or \"novatek,irq-gpio\"\n");
		return -ENOENT;
	}

	ret = gpiod_to_irq(ts->irq_gpio);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to map irq gpio\n");

	ts->irq = ret;

	return 0;
}

static int nvt_pinctrl_init(struct nvt_ts_data *ts)
{
	struct device *dev = &ts->spi->dev;
	struct pinctrl_state *active, *suspend;
	struct pinctrl *p;

	p = devm_pinctrl_get(dev);
	if (IS_ERR(p)) {
		if (PTR_ERR(p) == -EPROBE_DEFER)
			return -EPROBE_DEFER;

		dev_info(dev, "no pinctrl, keeping the default pin state\n");
		return 0;
	}

	active = pinctrl_lookup_state(p, "pmx_ts_active");
	suspend = pinctrl_lookup_state(p, "pmx_ts_suspend");
	if (IS_ERR(active) || IS_ERR(suspend)) {
		dev_info(dev, "no pmx_ts_active/pmx_ts_suspend states, keeping the default pin state\n");
		return 0;
	}

	ts->pinctrl = p;
	ts->pinctrl_active = active;
	ts->pinctrl_suspend = suspend;

	return pinctrl_select_state(p, active);
}

static int nvt_irq_request(struct nvt_ts_data *ts)
{
	unsigned int trigger;
	int ret;

	trigger = irq_get_trigger_type(ts->irq);
	if (!trigger)
		trigger = IRQ_TYPE_EDGE_RISING;	/* vendor INT_TRIGGER_TYPE */

	ret = devm_request_threaded_irq(&ts->spi->dev, ts->irq, NULL,
					nvt_ts_irq_handler,
					trigger | IRQF_ONESHOT, NVT_SPI_NAME,
					ts);
	if (ret)
		dev_err_probe(&ts->spi->dev, ret, "failed to request irq %d\n",
			      ts->irq);

	return ret;
}

static int nvt_ts_suspend(struct device *dev)
{
	struct nvt_ts_data *ts = dev_get_drvdata(dev);
	int ret;

	if (ts->suspended)
		return 0;

	disable_irq(ts->irq);

	mutex_lock(&ts->lock);
	ts->suspended = true;

	ret = nvt_write_addr(ts, NVT_EVENT_BUF_ADDR | NVT_EVENT_HOST_CMD,
			     NVT_HOST_CMD_DEEP_SLEEP);
	if (ret)
		dev_err(dev, "failed to send the deep sleep command: %d\n", ret);

	if (ts->pinctrl) {
		ret = pinctrl_select_state(ts->pinctrl, ts->pinctrl_suspend);
		if (ret)
			dev_err(dev, "failed to select the suspend pin state: %d\n",
				ret);
	}

	mutex_unlock(&ts->lock);

	nvt_release_touches(ts);
	msleep(50);

	return 0;
}

static int nvt_ts_resume(struct device *dev)
{
	struct nvt_ts_data *ts = dev_get_drvdata(dev);
	int ret;

	/*
	 * ts->suspended also tracks that the interrupt is disabled, so a failed
	 * resume keeps it disabled and the next resume retries the download.
	 */
	if (!ts->suspended)
		return 0;

	mutex_lock(&ts->lock);

	if (ts->pinctrl) {
		ret = pinctrl_select_state(ts->pinctrl, ts->pinctrl_active);
		if (ret)
			dev_err(dev, "failed to select the active pin state: %d\n",
				ret);
	}

	if (ts->reset_gpio)
		gpiod_set_value_cansleep(ts->reset_gpio, 0);	/* deassert, active-low */

	/* The display reset in the resume sequence wipes the firmware SRAM. */
	ret = nvt_fw_download(ts);
	if (ret) {
		dev_err(dev, "firmware reload failed: %d\n", ret);
		goto out_unlock;
	}

	ret = nvt_check_fw_reset_state(ts, NVT_RESET_STATE_REK);
	if (ret)
		goto out_unlock;

	ts->suspended = false;

	mutex_unlock(&ts->lock);

	enable_irq(ts->irq);

	return 0;

out_unlock:
	mutex_unlock(&ts->lock);

	return ret;
}

static int nvt_ts_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct nvt_ts_data *ts;
	int ret;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->spi = spi;
	spi_set_drvdata(spi, ts);

	mutex_init(&ts->lock);
	mutex_init(&ts->xbuf_lock);

	if (spi->master->flags & SPI_MASTER_HALF_DUPLEX) {
		dev_err(dev, "SPI master does not support full duplex\n");
		return -EIO;
	}

	spi->bits_per_word = 8;
	spi->mode = SPI_MODE_0;
	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(dev, ret, "SPI setup failed\n");

	ts->xbuf = devm_kzalloc(dev, NVT_TRANSFER_LEN + 2, GFP_KERNEL);
	ts->rbuf = devm_kzalloc(dev, NVT_MAX_READ_LEN, GFP_KERNEL);
	if (!ts->xbuf || !ts->rbuf)
		return -ENOMEM;

	ret = nvt_parse_dt(ts);
	if (ret)
		return ret;

	ret = nvt_gpio_init(ts);
	if (ret)
		return ret;

	ret = nvt_pinctrl_init(ts);
	if (ret)
		return ret;

	mutex_lock(&ts->lock);

	/* The controller boots into its bootloader: no firmware in SRAM yet. */
	ret = nvt_eng_reset(ts);
	if (ret)
		goto out_unlock;

	if (ts->reset_gpio) {
		/* Deassert reset (logical 0 = physical high) so the controller
		 * boots and answers SPI; vendor gpio_set_value(rst, 1).
		 */
		gpiod_set_value_cansleep(ts->reset_gpio, 0);
		usleep_range(10000, 11000);	/* POR */
	}

	ret = nvt_check_chip_id(ts, NVT_CHIP_VER_TRIM_ADDR);
	if (ret) {
		dev_info(dev, "retrying with the old trim address\n");
		ret = nvt_check_chip_id(ts, NVT_CHIP_VER_TRIM_OLD_ADDR);
	}
	if (ret) {
		dev_err(dev, "no Novatek NT36523 on this SPI bus\n");
		goto out_unlock;
	}

	ret = nvt_fw_download(ts);
	if (ret) {
		dev_err(dev, "firmware download failed: %d\n", ret);
		goto out_unlock;
	}

	ret = nvt_get_fw_info(ts);
	if (ret)
		goto out_unlock;

	ret = nvt_check_fw_reset_state(ts, NVT_RESET_STATE_REK);
	if (ret)
		goto out_unlock;

	ret = nvt_input_setup(ts);
	if (ret)
		goto out_unlock;

	mutex_unlock(&ts->lock);

	ret = nvt_irq_request(ts);
	if (ret)
		return ret;

	dev_info(dev, "NT36523 touchscreen ready\n");

	return 0;

out_unlock:
	mutex_unlock(&ts->lock);

	return ret;
}

static const struct of_device_id nvt_of_match[] = {
	{ .compatible = NVT_OF_COMPATIBLE },
	{ }
};
MODULE_DEVICE_TABLE(of, nvt_of_match);

static const struct spi_device_id nvt_spi_id[] = {
	{ "NVT-ts", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, nvt_spi_id);

static const struct dev_pm_ops nvt_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(nvt_ts_suspend, nvt_ts_resume)
};

static struct spi_driver nvt_spi_driver = {
	.probe = nvt_ts_probe,
	.id_table = nvt_spi_id,
	.driver = {
		.name = NVT_SPI_NAME,
		.of_match_table = nvt_of_match,
		.pm = &nvt_pm_ops,
	},
};
module_spi_driver(nvt_spi_driver);

MODULE_DESCRIPTION("Novatek NT36523 SPI touchscreen driver");
MODULE_LICENSE("GPL");
