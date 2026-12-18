/*
 * leds-aw20108.c   aw20108 led module
 *
 * Copyright (c) 2018 AWINIC Technology CO., LTD
 *
 *  Author: Joseph <zhangzetao@awinic.com.cn>
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/of_gpio.h>
#include <linux/of_irq.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
#include <linux/leds.h>
#include <linux/rtc.h>
#include <linux/timekeeping.h>
#include "leds-aw20108.h"
#include "leds-aw20108-reg.h"

/******************************************************
 *
 * Marco
 *
 ******************************************************/
#define AW20108_I2C_NAME "aw20108_led"
#define AW20108_LED_NAME "aw20108_led"

#define AW20108_DRIVER_VERSION "v1.9.0"
#define AW20108_VENDOR_NAME "awinic"

#define AW_I2C_RETRIES 2
#define AW_I2C_RETRY_DELAY 1
#define AW_READ_CHIPID_RETRIES 2
#define AW_READ_CHIPID_RETRY_DELAY 1

struct pinctrl *pinctrl_aw20108;
struct pinctrl_state *aw20108_pins_cfg, *aw20108_rst_output0,
		*aw20108_rst_output1;
unsigned int aw20108debounce;
struct aw20108 *g_aw20108;

const struct of_device_id aw20108_of_match[] = {
	{.compatible = "awinic,aw20108_led",},
	{},
};

static char dev_color[6] = "BLACK";

#define AW20108_BLACK_IMAX AW20108_IMAX_20mA
#define AW20108_WHITE_IMAX AW20108_IMAX_20mA

static unsigned char video_indicator_val = 0;

#define FACTORY_TEST_MATRIX_COUNT		(8)
#define FACTORY_TEST_VIDEO_COUNT		(2)

#define FACTORY_TEST_INTERVAL_MS		(500)
#define FACTORY_TEST_MARQUEE_INTERVAL_MS	(32)

/*
static int local_mapping_channels[VALID_CHANNEL] = {
	0, 1, 2,
	3, 4, 5,
	6, 7, 8,
	12, 13, 14,
	15, 16, 17,
	18, 19, 20,
	24, 25, 26,
	27, 28, 29,
	30, 31, 32,
	36, 37, 38,
	39, 40, 41,
	42, 43, 44,
	48, 49, 50,
	51, 52, 53,
	54, 55, 56,
	60, 61, 62,
	63, 64, 65,
	66, 67, 68,
	72, 73, 74,
	75, 76, 77,
	78, 79, 80,
	84, 85, 86,
	87, 88, 89,
};
*/

static int log_level = 0;

#define DRV_LOG_TAG "[GlyphDrv] "

#define LOG_INFO(fmt, ...) \
	do { \
		if (log_level == 0 || log_level == 0xFF) \
			pr_info(DRV_LOG_TAG fmt, ##__VA_ARGS__); \
	} while (0)

#define LOG_ERR(fmt, ...) \
	do { \
		if (log_level == 0 || log_level == 1 || log_level == 0xFF) \
			pr_err(DRV_LOG_TAG fmt, ##__VA_ARGS__); \
	} while (0)

#define LOG_DBG(fmt, ...) \
	do { \
		if (log_level == 0xFF) \
			pr_info(DRV_LOG_TAG fmt, ##__VA_ARGS__); \
	} while (0)

/******************************************************
 *
 * aw20108 led parameter
 *
 ******************************************************/
#define AW20108_CFG_NAME_MAX			(64)
#if defined(AW20108_BIN_CONFIG)
static char aw20108_cfg_name[][AW20108_CFG_NAME_MAX] = {
	{"aw20108_led_all_on.bin"},
	{"aw20108_led_red_on.bin"},
	{"aw20108_led_green_on.bin"},
	{"aw20108_led_blue_on.bin"},
	{"aw20108_led_breath_forever.bin"},
	{"aw20108_cfg_led_off.bin"},
};
#elif defined(AW20108_ARRAY_CONFIG)
AW20108_CFG aw20108_cfg_array[] = {
	{aw20108_led_all_on, sizeof(aw20108_led_all_on)},
	{aw20108_led_red_on, sizeof(aw20108_led_red_on)},
	{aw20108_led_green_on, sizeof(aw20108_led_green_on)},
	{aw20108_led_blue_on, sizeof(aw20108_led_blue_on)},
	{aw20108_led_breath_forever, sizeof(aw20108_led_breath_forever)},
	{aw20108_cfg_led_off, sizeof(aw20108_cfg_led_off)}
};
#else
#endif

#define AW20108_IMAX_NAME_MAX			(32)
static char aw20108_imax_name[][AW20108_IMAX_NAME_MAX] = {
	{"AW20108_IMAX_10mA"},
	{"AW20108_IMAX_20mA"},
	{"AW20108_IMAX_30mA"},
	{"AW20108_IMAX_40mA"},
	{"AW20108_IMAX_60mA"},
	{"AW20108_IMAX_80mA"},
	{"AW20108_IMAX_120mA"},
	{"AW20108_IMAX_160mA"},
	{"AW20108_IMAX_3P3mA"},
	{"AW20108_IMAX_6P7mA"},
	{"AW20108_IMAX_10P0mA"},
	{"AW20108_IMAX_13P3mA"},
	{"AW20108_IMAX_20P0mA"},
	{"AW20108_IMAX_26P7mA"},
	{"AW20108_IMAX_40P0mA"},
	{"AW20108_IMAX_53P3mA"},
};

static DECLARE_WAIT_QUEUE_HEAD(aw20108_waitq);
int ev_happen = 0;
char ev_code = '0';

/*
* Function
*/
static int aw20108_hw_reset(struct aw20108 *aw20108);
static int aw20108_led_init(struct aw20108 *aw20108);

/******************************************************
 *
 * aw20108 i2c write/read
 *
 ******************************************************/
static int aw20108_i2c_write_block(struct aw20108 *aw20108,
				unsigned char reg_addr, u8 length, unsigned char * reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;
	u8 buf[128] = {0};

	struct i2c_msg msg = {
		.addr = aw20108->i2c->addr,
		.flags = 0,
		.buf = buf,
		.len = length + 1
	};

	/* Copy Register Address. */
	buf[0] = reg_addr;

	/* Copy Register Data. */
	memcpy(&buf[1], reg_data, length);

	while (cnt < AW_I2C_RETRIES) {
		ret =
			i2c_transfer(aw20108->i2c->adapter, &msg, 1);
		if (ret < 0) {
			LOG_ERR("%s: i2c_write cnt=%d error=%d\n", __func__, cnt,
				ret);
		} else {
			break;
		}
		cnt++;
		msleep(AW_I2C_RETRY_DELAY);
	}

	return ret;
}

/*
static int aw20108_i2c_writes(struct aw20108 *aw20108,
		unsigned char reg_addr, unsigned char *buf, unsigned int len)
{
	int ret = -1;
	unsigned char *data;

	data = kmalloc(len+1, GFP_KERNEL);
	if (data == NULL) {
		LOG_ERR("%s: can not allocate memory\n", __func__);
		return  -ENOMEM;
	}

	data[0] = reg_addr;
	memcpy(&data[1], buf, len);

	ret = i2c_master_send(aw20108->i2c, data, len+1);
	if (ret < 0) {
		LOG_ERR("%s: i2c master send [0x%x] error\n",
				__func__, aw20108->i2c->addr);
	}

	kfree(data);

	return ret;
}

static int aw20108_i2c_reads(struct aw20108 *aw20108,
		unsigned char reg_addr, unsigned char *buf, unsigned int len)
{
	int ret = 0;
	unsigned char *rdbuf = NULL;

	struct i2c_msg msgs[] = {
		{
			.addr	= aw20108->i2c->addr,
			.flags	= 0,
			.len	= 1,
			.buf	= &reg_addr,
		},
		{
			.addr	= aw20108->i2c->addr,
			.flags	= I2C_M_RD,
			.len	= len,
		},
	};

	if (aw20108->i2c == NULL) {
		LOG_ERR("msg %s i2c client is NULL\n", __func__);
		return -ENODEV;
	}

	rdbuf = kmalloc(len, GFP_KERNEL);
	if (rdbuf == NULL) {
		LOG_ERR("%s: can not allocate memory\n", __func__);
		return	-ENOMEM;
	}

	msgs[1].buf = rdbuf;

	ret = i2c_transfer(aw20108->i2c->adapter, msgs,
			sizeof(msgs)/sizeof(msgs[0]));
	if (ret < 0)
		LOG_ERR("msg %s i2c read error: %d\n", __func__, ret);
	if (buf != NULL)
		memcpy(buf, rdbuf, len);

	kfree(rdbuf);

	return ret;
}
*/

static int aw20108_i2c_write(struct aw20108 *aw20108,
		unsigned char reg_addr, unsigned char reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < AW_I2C_RETRIES) {
		ret = i2c_smbus_write_byte_data(aw20108->i2c,
				reg_addr, reg_data);
		if (ret < 0) {
			LOG_ERR("%s: i2c_write cnt=%d error=%d\n",
					__func__, cnt, ret);
		} else {
			break;
		}
		cnt++;
		msleep(AW_I2C_RETRY_DELAY);
	}

	return ret;
}

static int aw20108_i2c_read(struct aw20108 *aw20108,
		unsigned char reg_addr, unsigned char *reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	while (cnt < AW_I2C_RETRIES) {
		ret = i2c_smbus_read_byte_data(aw20108->i2c, reg_addr);
		if (ret < 0) {
			LOG_ERR("%s: i2c_read cnt=%d error=%d\n",
					__func__, cnt, ret);
		} else {
			*reg_data = ret;
			break;
		}
		cnt++;
		msleep(AW_I2C_RETRY_DELAY);
	}

	return ret;
}

static int aw20108_i2c_write_bits(struct aw20108 *aw20108,
		unsigned char reg_addr, unsigned int mask, unsigned char reg_data)
{
	unsigned char reg_val;

	aw20108_i2c_read(aw20108, reg_addr, &reg_val);
	reg_val &= mask;
	reg_val |= (reg_data & (~mask));
	aw20108_i2c_write(aw20108, reg_addr, reg_val);

	return 0;
}

/*****************************************************
 *
 * aw20108 led cfg
 *
 *****************************************************/
static int aw20108_reg_page_cfg(struct aw20108 *aw20108, unsigned char page)
{
	aw20108_i2c_write(aw20108, REG_PAGE, page);

	return 0;
}

static int aw20108_imax_cfg(struct aw20108 *aw20108, unsigned char imax)
{
	if (imax > 0xF)
		imax = 0xF;

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
	aw20108_i2c_write_bits(aw20108, REG_GCCR, BIT_IMAX_MASK, imax << 4);

	return 0;
}

/*
* Ignore
static int aw20108_dbgdim_cfg(struct aw20108 *aw20108, unsigned int data)
{
	int i;

	aw20108_i2c_write(aw20108, 0xF0, 0xC4);

	for (i = 0; i < AW20108_REG_NUM_PAG4; i = i + 2) {
		aw20108->rgbcolor = data;
		aw20108_i2c_write(aw20108, i, aw20108->rgbcolor);
	}

	return 0;
}

static int aw20108_dbgfdad_cfg(struct aw20108 *aw20108, unsigned int data)
{
	int i;

	aw20108_i2c_write(aw20108, 0xF0, 0xC4);

	for (i = 1; i < AW20108_REG_NUM_PAG4; i = i + 2) {
		aw20108->rgbcolor = data;
		aw20108_i2c_write(aw20108, i, aw20108->rgbcolor);
	}

	return 0;
}
*/

static void aw20108_brightness_work(struct work_struct *work)
{
	struct aw20108 *aw20108 =
			container_of(work, struct aw20108, brightness_work);
	int j = 0, num = 0;;
	unsigned char brightness[ALL_CHANNEL] = {0};

	memset(brightness, 0, ALL_CHANNEL);
	LOG_INFO("%s: brightness @%d\n", __func__, aw20108->cdev.brightness);

	if (aw20108->cdev.brightness > aw20108->cdev.max_brightness)
		aw20108->cdev.brightness = aw20108->cdev.max_brightness;

	/*
	if (aw20108->cdev.brightness) {
		aw20108_i2c_write(aw20108, 0xF0, 0xC0);
		aw20108_i2c_write(aw20108, 0x01, 0x00);
		aw20108_dbgdim_cfg(aw20108, AW20108_DBGCTR_DIM);
		aw20108_dbgfdad_cfg(aw20108, aw20108->cdev.brightness);
	} else {
		aw20108_dbgdim_cfg(aw20108, 0x00);
		aw20108_dbgfdad_cfg(aw20108, 0);
		aw20108_i2c_write(aw20108, 0xF0, 0xC0);
		aw20108_i2c_write(aw20108, 0x01, 0x80);
	}
	*/

	if (aw20108->cdev.brightness) {
		if (aw20108->operating_mode == OP_MODE_POWER_OFF) {
			aw20108_hw_reset(aw20108);
			aw20108_led_init(aw20108);
			/*Active mode */
			aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
			aw20108_i2c_write_bits(aw20108, REG_WORK_MODE, BIT_SLPCR_SLEEP_MASK, BIT_SLPCR_SLEEP_DISABLE);
			aw20108->operating_mode = OP_MODE_ACTIVE;
		} else if (aw20108->operating_mode == OP_MODE_STAND_BY) {
			aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
			aw20108_i2c_write_bits(aw20108, REG_WORK_MODE, BIT_SLPCR_SLEEP_MASK, BIT_SLPCR_SLEEP_DISABLE);
			aw20108->operating_mode = OP_MODE_ACTIVE;
		}
		for (j = 0; j < aw20108->mapping_channels; j++) {
			num = aw20108->mapping_array[j];
			brightness[num] = aw20108->cdev.brightness;
		}
	}
	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/
}

static void aw20108_set_brightness(struct led_classdev *cdev,
		enum led_brightness brightness)
{
	struct aw20108 *aw20108 = container_of(cdev, struct aw20108, cdev);
	int aw20108_led_fw_support = 0;

#ifdef AW20108_ENABLE_LED_FRAMEWORK
	aw20108_led_fw_support = 1;
#endif

	aw20108->cdev.brightness = brightness;

	if (aw20108_led_fw_support)
		schedule_work(&aw20108->brightness_work);
}

/*****************************************************
 *
 * firmware/cfg update
 *
 *****************************************************/
#if defined(AW20108_ARRAY_CONFIG)
static void aw20108_update_cfg_array(struct aw20108 *aw20108,
		unsigned char *p_cfg_data, unsigned int cfg_size)
{
	unsigned int i = 0;
	unsigned char page = 0;

	for (i = 0; i < cfg_size; i += 2) {
		aw20108_i2c_write(aw20108, p_cfg_data[i], p_cfg_data[i + 1]);
		if (p_cfg_data[i] == 0xf0)
			page = p_cfg_data[i + 1];
		if ((page == AW20108_REG_PAGE0) && (p_cfg_data[i] == REG_SWRST)
				&& (p_cfg_data[i + 1] == 0x01))
			usleep_range(2000, 2500);
	}
}

static int aw20108_cfg_update_array(struct aw20108 *aw20108)
{
	LOG_INFO("%s: enter\n", __func__);

	aw20108_update_cfg_array(aw20108,
			(aw20108_cfg_array[aw20108->effect].p),
			aw20108_cfg_array[aw20108->effect].count);
	return 0;
}
#endif

#if defined(AW20108_BIN_CONFIG)
static void aw20108_cfg_loaded(const struct firmware *cont, void *context)
{
	struct aw20108 *aw20108 = context;
	int i = 0;
	unsigned char page = 0;
	unsigned char reg_addr = 0;
	unsigned char reg_val = 0;

	LOG_INFO("%s: enter\n", __func__);

	if (!cont) {
		LOG_INFO("%s: failed to read %s\n", __func__,
				aw20108_cfg_name[aw20108->effect]);
		release_firmware(cont);
		return;
	}

	mutex_lock(&aw20108->cfg_lock);
	LOG_INFO("%s: loaded %s - size: %zu\n", __func__,
			aw20108_cfg_name[aw20108->effect], cont ? cont->size : 0);
	for (i = 0; i < cont->size; i += 2) {
		if (*(cont->data + i) == 0xf0)
				page = *(cont->data + i + 1);
		aw20108_i2c_write(aw20108, *(cont->data + i),
				*(cont->data + i + 1));
		LOG_DBG("%s: addr:0x%02x, data:0x%02x\n", __func__,
				*(cont->data + i), *(cont->data + i + 1));

		if (page == AW20108_REG_PAGE0) {
			reg_addr = *(cont->data + i);
			reg_val = *(cont->data + i + 1);
			/* gcr chip enable delay */
			if ((reg_addr == REG_SWRST) && (reg_val == 0x01))
					usleep_range(2000, 2500);
		}
	}

	release_firmware(cont);
	mutex_unlock(&aw20108->cfg_lock);
	LOG_INFO("%s: cfg update complete\n", __func__);

}

static int aw20108_cfg_update(struct aw20108 *aw20108)
{
	int ret;

	LOG_INFO("%s: enter\n", __func__);
	ret = 0;

	if (aw20108->effect < (sizeof(aw20108_cfg_name) /
			AW20108_CFG_NAME_MAX)) {
		LOG_INFO("%s: cfg name=%s\n", __func__,
				aw20108_cfg_name[aw20108->effect]);
	} else {
		LOG_ERR("%s: effect 0x%02x over s value\n", __func__,
				aw20108->effect);
		return (-1);
	}

	return request_firmware_nowait(THIS_MODULE, FW_ACTION_HOTPLUG,
			aw20108_cfg_name[aw20108->effect],
			aw20108->dev, GFP_KERNEL, aw20108,
			aw20108_cfg_loaded);
}
#endif

static int aw20108_hw_reset(struct aw20108 *aw20108)
{
	LOG_INFO("%s: reset_gpio@%d \n", __func__, aw20108->reset_gpio);

	if (aw20108 && gpio_is_valid(aw20108->reset_gpio)) {
		gpio_set_value_cansleep(aw20108->reset_gpio, 0);
		msleep(1);
		gpio_set_value_cansleep(aw20108->reset_gpio, 1);
		usleep_range(2000, 2500);
	} else {
		LOG_ERR("%s: failed\n", __func__);
	}

	LOG_INFO("%s: reset_gpio@%d End\n", __func__, aw20108->reset_gpio);

	return 0;
}

static int aw20108_hw_off(struct aw20108 *aw20108)
{
	LOG_INFO("%s: reset_gpio@%d \n", __func__, aw20108->reset_gpio);

	if (aw20108 && gpio_is_valid(aw20108->reset_gpio)) {
		gpio_set_value_cansleep(aw20108->reset_gpio, 0);
		msleep(1);
		LOG_INFO("%s: set gpio low\n", __func__);
	} else {
		LOG_ERR("%s: failed\n", __func__);
	}

	return 0;
}

static void aw20108_update_current_config(struct aw20108 *aw20108, int color_type)
{
	if (color_type < 0)
		return;

	switch (color_type) {
		case COLOR_WHITE:
			aw20108->imax = AW20108_IMAX_20mA;
			aw20108->dim_matrix = 15;
			aw20108->dim_video = 15;
			break;
		case COLOR_BLACK:
			aw20108->imax = AW20108_IMAX_20mA;
			aw20108->dim_matrix = 20;
			aw20108->dim_video = 20;
			break;
		case COLOR_PINK:
			aw20108->imax = AW20108_IMAX_20mA;
			aw20108->dim_matrix = 17;
			aw20108->dim_video = 17;
			break;
		case COLOR_GREEN:
			aw20108->imax = AW20108_IMAX_20mA;
			aw20108->dim_matrix = 17;
			aw20108->dim_video = 17;
			break;
		default:
			LOG_ERR("%s: unknown color_type %d\n", __func__, color_type);
			break;
	}
}

static int aw20108_led_init(struct aw20108 *aw20108)
{
	int i;
	unsigned char reg_val[ALL_CHANNEL] = {0};

	LOG_INFO("%s: dev_color %s imax 0x%x DIM matrix 0x%x video 0x%x\n",
		__func__, dev_color, aw20108->imax, aw20108->dim_matrix, aw20108->dim_video);

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
	/*Reset the driver ic */
	aw20108_i2c_write(aw20108, REG_SWRST, 0x01);
	usleep_range(2500, 3500);
	/*Active mode: !!!! Notice Sleep mode can only config page0 */
	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
	aw20108_i2c_write(aw20108, REG_WORK_MODE, 0x0);

	/*De-ghost configuration */
	aw20108_i2c_write(aw20108, REG_DGDRV, 0x7D);
	aw20108_i2c_write(aw20108, REG_DGCFG, 0x3B);

	/*Global: Imax config */
	aw20108_imax_cfg(aw20108, aw20108->imax);
	/*Current Switch Number Selection, open all selection */
	aw20108_i2c_write(aw20108, REG_SIZE, 0x08);
	/*Make LEDs ALLON */
	aw20108_i2c_write_bits(aw20108, REG_GCCR, BIT_GCR_ALLON_MASK, BIT_GCR_ALLON);

	/*DIM Config */
	for (i = 0; i < ALL_CHANNEL; i++) {
		reg_val[i] = aw20108->dim_matrix;
	}
	for (i = 0; i < aw20108->extern_channels; i++) {
		reg_val[aw20108->extern_array[i]] = aw20108->dim_video;
	}
	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE1);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, reg_val);

	/*Fade Config */
	for (i = 0; i < ALL_CHANNEL; i++) {
		reg_val[i] = 0x0;
	}
	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, reg_val);

	return 0;
}

static void aw20108_clean_buf(struct aw20108 *aw20108, int status)
{
	struct mmap_buf_format *opbuf = aw20108->start_buf;
	int i = 0;

	for (i = 0; i < LED_MMAP_BUF_SUM; i++) {
		memset(opbuf->data, 0, LED_MMAP_BUF_SIZE * 2);
		opbuf->status = status;
		opbuf = opbuf->kernel_next;
	}
}

static void aw20108_lamps_effect_work(struct work_struct *work)
{
	struct delayed_work *dwork = to_delayed_work(work);
	struct aw20108 *aw20108 = container_of(dwork, struct aw20108,
			factory_lamps_work);
	unsigned char frame_brightness[ALL_CHANNEL] = {0};
	unsigned char brightness[ALL_CHANNEL] = {0};
	int i = 0, j = 0, num = 0;

	LOG_INFO("lamp effect working type@%d step %d\n",
		aw20108->current_factory_test_type, aw20108->current_factory_test_step);

	if (aw20108->current_factory_test_type == FACTORY_TEST_MATRIX) {
		i = aw20108->current_factory_test_step * 9;
		for (j = 0; (i + j < aw20108->mapping_channels) && (j < 9); j++) {
			frame_brightness[i + j] = aw20108->current_factory_test_br;
		}
		for (j = 0; j < aw20108->mapping_channels; j++) {
			num = aw20108->mapping_array[j];
			brightness[num] = frame_brightness[j];
		}
		aw20108->current_factory_test_step = (aw20108->current_factory_test_step + 1) % FACTORY_TEST_MATRIX_COUNT;
	}
	if (aw20108->current_factory_test_type == FACTORY_TEST_VIDEO) {
		if (aw20108->current_factory_test_step == 0) {
			for (j = 0; j < aw20108->extern_channels; j++) {
				num = aw20108->extern_array[j];
				brightness[num] = aw20108->current_factory_test_br;
			}
		} else {
			for (j = 0; j < aw20108->extern_channels; j++) {
				num = aw20108->extern_array[j];
				brightness[num] = 0;
			}
		}
		aw20108->current_factory_test_step = (aw20108->current_factory_test_step + 1) % FACTORY_TEST_VIDEO_COUNT;
	}
	if (aw20108->current_factory_test_type == FACTORY_TEST_MARQUEE) {
		num = aw20108->mapping_array[aw20108->current_factory_test_step];
		brightness[num] = aw20108->current_factory_test_br;
		aw20108->current_factory_test_step = (aw20108->current_factory_test_step + 1) % aw20108->mapping_channels;
	}
	if (aw20108->current_factory_test_type == FACTORY_TEST_SINGLE_POINT) {
		if (aw20108->current_factory_test_step < aw20108->mapping_channels) {
			num = aw20108->mapping_array[aw20108->current_factory_test_step];
			brightness[num] = aw20108->current_factory_test_br;
		}
	}

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/

	switch (aw20108->current_factory_test_type) {
		case FACTORY_TEST_MATRIX:
		case FACTORY_TEST_VIDEO:
			schedule_delayed_work(&aw20108->factory_lamps_work, msecs_to_jiffies(FACTORY_TEST_INTERVAL_MS));
			break;
		case FACTORY_TEST_MARQUEE:
			schedule_delayed_work(&aw20108->factory_lamps_work, msecs_to_jiffies(FACTORY_TEST_MARQUEE_INTERVAL_MS));
			break;
		default:
			break;
	}
}


#define MAX_BRIGHTNESS 4095
static void aw20108_leds_effect_work(struct work_struct *work)
{
	struct aw20108 *aw20108 = container_of(work, struct aw20108,
			leds_effect_work);
	uint32_t retry = 0;
	unsigned char brightness[ALL_CHANNEL] = {0};
	ktime_t start, runtime, delay;
	int i = 0, j = 0, num = 0;
	unsigned long usec;

	pm_stay_awake(aw20108->dev);

	aw20108->curr_buf = aw20108->start_buf;
	LOG_INFO("effect working status IdxBuf@%d status 0x%x length %d sec_num %d stream_mode %d\n",
		aw20108->curr_buf->bit, aw20108->curr_buf->status, aw20108->curr_buf->length,
		aw20108->sec_num, aw20108->stream_mode);

	do {
		if (READ_ONCE(aw20108->curr_buf->status) == MMAP_BUF_DATA_VALID) {
			smp_rmb();
			if (aw20108->sec_num == VALID_CHANNEL) {
				LOG_INFO("effect working IdxBuf@%d length %d br %d indicator %d\n",
					aw20108->curr_buf->bit, aw20108->curr_buf->length, aw20108->curr_buf->brightness, video_indicator_val);
				for (i = 0; i < aw20108->curr_buf->length; i += VALID_CHANNEL) {
					start = ktime_get();
					memset(brightness, 0, ALL_CHANNEL);
					for (j = 0; j < aw20108->mapping_channels; j++) {
						num = aw20108->mapping_array[j];
						brightness[num] = aw20108->curr_buf->data[i+j]*aw20108->curr_buf->brightness/MAX_BRIGHTNESS;
					}
					if (video_indicator_val) {
						for (j = 0; j < aw20108->extern_channels; j++) {
							num = aw20108->extern_array[j];
							brightness[num] = video_indicator_val;
						}
					}
					if (aw20108->stream_mode == 0) {
						LOG_INFO("effect working break before play stream_mode@%d\n", aw20108->stream_mode);
						break;
					}
					aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
					aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/
					if (aw20108->stream_mode == 0) {
						LOG_INFO("effect working break after play stream_mode@%d\n", aw20108->stream_mode);
						break;
					}
					runtime = ktime_sub(ktime_get(), start);
					delay = 16666 * 1000 - runtime; //ns
					if (delay > 0) {
						usec = delay / 1000;
						usleep_range(usec, usec + 500);
					}
					if (aw20108->stream_mode == 0) {
						LOG_INFO("effect working break after next frame\n");
						break;
					}
				}
				if (aw20108->stream_mode == 0) {
					LOG_INFO("effect working break length@%d stream_mode@%d\n", aw20108->curr_buf->length, aw20108->stream_mode);
					break;
				}
			}
			aw20108->curr_buf->length = 0;
			smp_store_release(&aw20108->curr_buf->status, MMAP_BUF_DATA_INVALID);
			aw20108->curr_buf = aw20108->curr_buf->kernel_next;
			retry = 0;
		} else if (READ_ONCE(aw20108->curr_buf->status) == MMAP_BUF_DATA_FINISHED) {
			LOG_INFO("effect working IdxBuf@%d status @finish\n", aw20108->curr_buf->bit);
			break;
		} else {
			if (aw20108->stream_mode == 0) {
				LOG_INFO("effect working break stream_mode@%d\n", aw20108->stream_mode);
				break;
			}
			LOG_INFO("effect working IdxBuf@%d status 0x%X waiting\n", aw20108->curr_buf->bit, aw20108->curr_buf->status);
			msleep(1);
		}
		if (aw20108->stream_mode == 0) {
			LOG_INFO("effect working break stream_mode@%d retry@%d\n", aw20108->stream_mode, retry);
			break;
		}
	} while (retry++ < 1000);

	/*
	* Reset the buffer status
	*/
	aw20108_clean_buf(aw20108, MMAP_BUF_DATA_FINISHED);

	memset(brightness, 0, ALL_CHANNEL);
	if (video_indicator_val) {
		for (j = 0; j < aw20108->extern_channels; j++) {
			num = aw20108->extern_array[j];
			brightness[num] = video_indicator_val;
		}
	}
	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/

	ev_happen = 1;
	ev_code = '1';
	LOG_INFO("ev_happen:%d ev_code:%c\n", ev_happen, ev_code);
	wake_up_interruptible(&aw20108_waitq);
	pm_relax(aw20108->dev);
}

static int justOpenOnce;
static int aw20108_open(struct inode *inode, struct file *filp)
{
	if (justOpenOnce == 0) {
		justOpenOnce++;
	}

	LOG_INFO("%s justOpenOnce %d\n", __func__, justOpenOnce);

	return 0;
}

static int aw20108_release(struct inode *inode, struct file *filp)
{
	if (justOpenOnce > 0) {
		LOG_INFO("Now the led_strips has been closed with %d\n", justOpenOnce);
		justOpenOnce = 0;
	} else {
		LOG_INFO("The the led_strips has already been closed!\n");
	}

	return 0;
}

static ssize_t aw20108_read(struct file *file, char __user *user, size_t size, loff_t *ppos)
{
	struct aw20108 *aw20108 = g_aw20108;
	int ret = 0;

	LOG_INFO("%s stream_mode@%d\n", __func__, aw20108->stream_mode);
	if (size != 1)
		return -EINVAL;

	wait_event_interruptible(aw20108_waitq, ev_happen);
	ret = copy_to_user(user, &ev_code, 1);
	if (ret == 0) {
		ev_code = '0';
		ev_happen = 0;
		return 1;
	}
	ev_code = '0';
	ev_happen = 0;

	return ret;
}

static int aw20108_mmap(struct file *filp, struct vm_area_struct *vma)
{
	struct aw20108 *aw20108 = g_aw20108;
	int ret = 0;

	if (!aw20108 || !aw20108->start_buf) {
		LOG_ERR("%s failed: invalid start_buf\n", __func__);
		return -EINVAL;
	}

	ret = remap_vmalloc_range(vma, aw20108->start_buf, 0);

	LOG_INFO("%s remap_vmalloc_range %d\n", __func__, ret);

	return ret;
}

static unsigned int aw20108_poll(struct file *file, poll_table *wait)
{
	struct aw20108 *aw20108 = g_aw20108;
	unsigned int mask = 0;

	LOG_INFO("%s stream_mode@%d ev_happen %d\n", __func__, aw20108->stream_mode, ev_happen);

	poll_wait(file, &aw20108_waitq, wait);
	if (ev_happen == 1) {
		mask |= POLLIN | POLLRDNORM;
	}
	LOG_INFO("%s stream_mode@%d ev_happen %d done\n", __func__, aw20108->stream_mode, ev_happen);

	return mask;
}

long aw20108_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct aw20108 *aw20108 = g_aw20108;

	void __user *argp = (void __user *)arg;
	unsigned char tmp;

	switch (cmd) {
		case LED_STRIPS_STREAM_MODE:
			if (copy_from_user(&aw20108->sec_num, argp, 1)) {
				return -EFAULT;
			}
			LOG_INFO("%s stream_mode @1 opMode %d sec_num:%d to start\n", __func__, aw20108->operating_mode, aw20108->sec_num);
			aw20108->stream_mode = 1;
			queue_work(aw20108->leds_workqueue, &aw20108->leds_effect_work);
			break;
		case LED_STRIPS_STOP_MODE:
			LOG_INFO("%s stream_mode @0 to stop\n", __func__);
			aw20108->stream_mode = 0;
			aw20108_clean_buf(aw20108, MMAP_BUF_DATA_FINISHED);
			break;
		case LED_STRIPS_ALWAYS_ON:
			tmp = aw20108->always_on;
			if (copy_from_user(&aw20108->always_on, argp, 1)) {
				return -EFAULT;
			}
			if (tmp != aw20108->always_on)
				LOG_INFO("%s always_on change @%d\n", __func__, aw20108->always_on);
			break;
		default:
			LOG_INFO("%s:No match Mode.\n", __func__);
			break;
	}

	return 0;
}

static const struct file_operations aw20108_ioctl_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = aw20108_ioctl,
	.open = aw20108_open,
	.read = aw20108_read,
	.mmap = aw20108_mmap,
	.poll = aw20108_poll,
	.release = aw20108_release,
#ifdef CONFIG_COMPAT
	.compat_ioctl = aw20108_ioctl,
#endif
};

static struct miscdevice led_strips_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "led_strips",
	.fops = &aw20108_ioctl_fops,
};

static ssize_t aw20108_factory_debug_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	int32_t var1 = 0, var2 = 0, var3 = 0, i = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	unsigned char reg_val;
	unsigned char update_matrix_indicator = 0;
	unsigned char cfg_found = 0;

	if (sscanf(buf, "%d %d %d", &var1, &var2, &var3) == 3) {
		update_matrix_indicator = 1;
		cfg_found = 1;
	} else if (sscanf(buf, "%d,%d,%d", &var1, &var2, &var3) == 3) {
		update_matrix_indicator = 0;
		cfg_found = 1;
	}

	if (cfg_found) {
		LOG_INFO("Factory debug zone@%d type@%d var@%d update_all@%d",
			var1, var2, var3, update_matrix_indicator);
		if (var1 == ZONE_MATRIX) {
			if (var2 == CFG_IMAX) {
				if (var3 > 0xF)
					var3 = 0xF;
				aw20108_imax_cfg(aw20108, var3);
				aw20108->imax = var3;
			}
			if (var2 == CFG_DIM) {
				reg_val = (unsigned char)(var3 & 0x3F);
				aw20108->dim_matrix = reg_val;
				if (update_matrix_indicator)
					aw20108->dim_video = reg_val;
				if (aw20108->operating_mode == OP_MODE_ACTIVE) {
					aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE1);
					for (i = 0; i < aw20108->mapping_channels; i++) {
						aw20108_i2c_write(aw20108, aw20108->mapping_array[i], reg_val);
					}
				}
			}
			if (var2 == CFG_FADE) {
				aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
				reg_val = (unsigned char)(var3 & 0xFF);
				for (i = 0; i < aw20108->mapping_channels; i++) {
					aw20108_i2c_write(aw20108, aw20108->mapping_array[i], reg_val);
				}
			}
		}
		if (var1 == ZONE_INDICATOR) {
			if (var2 == CFG_IMAX) {
				if (var3 > 0xF)
					var3 = 0xF;
				aw20108_imax_cfg(aw20108, var3);
				aw20108->imax = var3;
			}
			if (var2 == CFG_DIM) {
				reg_val = (unsigned char)(var3 & 0x3F);
				aw20108->dim_video = reg_val;
				if (aw20108->operating_mode == OP_MODE_ACTIVE) {
					aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE1);
					for (i = 0; i < aw20108->extern_channels; i++) {
						aw20108_i2c_write(aw20108, aw20108->extern_array[i], reg_val);
					}
				}
			}
			if (var2 == CFG_FADE) {
				aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
				reg_val = (unsigned char)(var3 & 0xFF);
				for (i = 0; i < aw20108->extern_channels; i++) {
					aw20108_i2c_write(aw20108, aw20108->extern_array[i], reg_val);
				}
			}
		}
	}

	return len;
}

static ssize_t aw20108_factory_debug_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	int len = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	len += snprintf(buf + len, PAGE_SIZE - len, "Imax 0x%02x(%s) DIM matrix 0x%x video 0x%x\n",
		aw20108->imax, aw20108_imax_name[aw20108->imax], aw20108->dim_matrix, aw20108->dim_video);

	return len;
}

static ssize_t aw20108_frame_brightness_store(struct device *dev,
						struct device_attribute *attr,
						const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	char ch = ' ';
	const char *p;
	int val = 0;
	unsigned int frame_brightness[ALL_CHANNEL];
	int frame_num = 0;
	unsigned int i, num;
	unsigned char brightness[ALL_CHANNEL] = {0};

	pm_stay_awake(aw20108->dev);
	frame_num = 0;
	if (sscanf(buf, "%d", &val) == 1) {
		frame_brightness[frame_num] = val;
		p = strchr(buf, ch);
		while (p) {
			p = p + 1;
			if (sscanf(p, "%d", &val) == 1) {
				frame_num++;
				frame_brightness[frame_num] = val;
				p = strchr(p, ch);
			} else {
				break;
			}
		}
		frame_num++;
	}

	LOG_INFO("frame_num @%d imax 0x%x mapping_channels %d\n", frame_num, aw20108->imax, aw20108->mapping_channels);

	if (frame_num == 1) {
		for (i = 0; i < aw20108->mapping_channels; i++) {
			num = aw20108->mapping_array[i];
			brightness[num] = frame_brightness[0];
		}
	} else if (frame_num == aw20108->mapping_channels) {
		for (i = 0; i < aw20108->mapping_channels; i++) {
			num = aw20108->mapping_array[i];
			brightness[num] = frame_brightness[i];
		}
	} else  if (frame_num == (aw20108->mapping_channels + aw20108->extern_channels)) {
		for (i = 0; i < aw20108->mapping_channels; i++) {
			num = aw20108->mapping_array[i];
			brightness[num] = frame_brightness[i];
		}
		for (i = 0; i < aw20108->extern_channels; i++) {
			num = aw20108->extern_array[i];
			brightness[num] = frame_brightness[aw20108->mapping_channels + i];
		}
	}

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/
	pm_relax(aw20108->dev);

	return len;
}

static ssize_t aw20108_single_brightness_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	unsigned int databuf[2] = { 0, 0 };
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	int i;

	if (sscanf(buf, "%d %d", &databuf[0], &databuf[1]) == 2) {
		LOG_INFO("%s: type %d brightness %d\n", __func__, databuf[0], databuf[1]);
		if (databuf[0] == INDICATOR_VIDEO) {
			aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
			video_indicator_val = databuf[1];
			for (i = 0; i < aw20108->extern_channels; i++) {
				aw20108_i2c_write(aw20108, aw20108->extern_array[i], databuf[1]);
			}
		}
	}

	return len;
}

static ssize_t aw20108_vendor_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	int len = 0;

	len += snprintf(buf + len, PAGE_SIZE - len, "%s\n", AW20108_VENDOR_NAME);

	return len;
}

static ssize_t aw20108_light_id_info_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	int32_t var1 = 0, var2 = 0;
	struct timespec64 ts;
	struct rtc_time tm;

	if (sscanf(buf, "%d %d", &var1, &var2) == 2) {
		ktime_get_real_ts64(&ts);
		rtc_time64_to_tm(ts.tv_sec, &tm);
		LOG_INFO("LightID: %d on %d %d-%02d-%02d %02d:%02d:%02d.%09lu UTC\n",
			var1, var2, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec);
	}

	return len;
}

static ssize_t aw20108_factory_test_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	int len = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	len += snprintf(buf + len, PAGE_SIZE - len, "%d\n", aw20108->current_factory_test_type);

	return len;
}

static ssize_t aw20108_factory_test_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	int32_t var1 = 0, var2 = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	unsigned char brightness[ALL_CHANNEL] = {0};

	if (sscanf(buf, "%d %d", &var1, &var2) == 2) {
		LOG_INFO("Factory Test new @%d br %d old %d br %d",
			var1, var2, aw20108->current_factory_test_type, aw20108->current_factory_test_br);
		if (var2 != 0) {
			if (aw20108->current_factory_test_type != FACTORY_TEST_NONE)
				cancel_delayed_work_sync(&aw20108->factory_lamps_work);
			aw20108->current_factory_test_type = var1;
			aw20108->current_factory_test_br = var2 > 0xFF ? 0xFF : var2;
			aw20108->current_factory_test_step = 0;
			if (aw20108->current_factory_test_type == FACTORY_TEST_SINGLE_POINT) {
				aw20108->current_factory_test_br = 0xFF;
				aw20108->current_factory_test_step = (var2 - 1) > 0xFF ? 0xFF : (var2 - 1);
			}
			schedule_delayed_work(&aw20108->factory_lamps_work, msecs_to_jiffies(FACTORY_TEST_INTERVAL_MS));
		} else {
			cancel_delayed_work_sync(&aw20108->factory_lamps_work);
			aw20108->current_factory_test_type = FACTORY_TEST_NONE;
			aw20108->current_factory_test_br = var2;
			aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
			aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/
		}
	}

	return len;
}

/******************************************************
 *
 * irq
 *
 ******************************************************/

static irqreturn_t aw20108_irq(int irq, void *data)
{
	struct aw20108 *aw20108 = data;
	unsigned char reg_val;

	LOG_INFO("%s: enter\n", __func__);

	aw20108_i2c_read(aw20108, REG_ISRFLT, &reg_val);
	LOG_INFO("%s: reg INTST=0x%x\n", __func__, reg_val);
	LOG_INFO("%s exit\n", __func__);

	return IRQ_HANDLED;
}

/*****************************************************
 *
 * device tree
 *
 *****************************************************/
static int aw20108_parse_dt(struct device *dev, struct aw20108 *aw20108,
		struct device_node *np)
{

	aw20108->reset_gpio = of_get_named_gpio(np, "reset-gpio", 0);
	if (aw20108->reset_gpio < 0) {
		dev_err(dev,
				"%s: no reset gpio provided, will not HW reset device\n",
				__func__);
		return (-1);
	} else {
		dev_info(dev, "%s: reset gpio provided ok\n", __func__);
	}
#ifdef AW20108_ENABLE_IRQ
	aw20108->irq_gpio = of_get_named_gpio(np, "irq-gpio", 0);
	if (aw20108->irq_gpio < 0) {
		dev_err(dev,
				"%s: no irq gpio provided, will not suppport intterupt\n",
				__func__);
		return (-1);
	} else {
		dev_info(dev, "%s: irq gpio provided ok\n", __func__);
	}
#else
	aw20108->irq_gpio = -1;
#endif //AW20108_ENABLE_IRQ
	return 0;
}

/*****************************************************
 *
 * check chip id
 *
 *****************************************************/
static int aw20108_read_chipid(struct aw20108 *aw20108)
{
	int ret = -1;
	unsigned char cnt = 0;
	unsigned char reg_val = 0;

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);

	while (cnt++ < AW_READ_CHIPID_RETRIES) {
		ret = aw20108_i2c_read(aw20108, REG_CHIPID, &reg_val);
		if (reg_val == AW20108_CHIPID) {
			LOG_INFO("This Chip is  AW20108    REG_ID: 0x%x\n",
					reg_val);
			return 0;
		} else if (ret < 0) {
			dev_err(aw20108->dev,
					"%s: failed to AW20108_REG_ID: %d\n", __func__, ret);
		} else {
			LOG_INFO("This Chip    read register   REG_ID: 0x%x\n",
					reg_val);
		}
		msleep(AW_READ_CHIPID_RETRY_DELAY);
	}

	return -EINVAL;
}

/******************************************************
 *
 * sys group attribute: reg
 *
 ******************************************************/
static ssize_t aw20108_reg_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	unsigned int databuf[2] = { 0, 0 };

	if (sscanf(buf, "%x %x", &databuf[0], &databuf[1]) == 2) {
		LOG_INFO("reg 0x%x write 0x%x\n", databuf[0], databuf[1]);
		aw20108_i2c_write(aw20108, databuf[0], databuf[1]);
	}

	return count;
}

static ssize_t aw20108_reg_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	ssize_t len = 0;
	unsigned int i = 0;
	unsigned char reg_val = 0;
	unsigned char reg_page = 0;

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
	for (i = 0; i < AW20108_REG_MAX; i++) {
		if (!reg_page) {
			if (!(aw20108_reg_access[i] & REG_RD_ACCESS))
				continue;
		}
		aw20108_i2c_read(aw20108, i, &reg_val);
		len += snprintf(buf + len, PAGE_SIZE - len,
				"reg:0x%02x=0x%02x\n", i, reg_val);
	}

	return len;
}

static ssize_t aw20108_hwen_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	unsigned int databuf[1] = { 0 };

	if (sscanf(buf, "%x", &databuf[0]) == 1) {
		if (databuf[0] == 1)
			aw20108_hw_reset(aw20108);
		else
			aw20108_hw_off(aw20108);
	}

	return count;
}

static ssize_t aw20108_hwen_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	ssize_t len = 0;

	len += snprintf(buf + len, PAGE_SIZE - len, "hwen=%d\n",
			gpio_get_value(aw20108->reset_gpio));

	return len;
}

static ssize_t aw20108_operating_mode_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	return sprintf(buf, "%d\n", aw20108->operating_mode);
}

static ssize_t aw20108_operating_mode_store(struct device *dev,
							struct device_attribute *attr,
							const char *buf, size_t len)
{
	unsigned int val;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	sscanf(buf, "%d", &val);

	LOG_INFO("%s: opMode %d -> %d imax %d addr 0x%x\n",
		__func__, aw20108->operating_mode, val,
		aw20108->imax, aw20108->i2c->addr);

	if (val == OP_MODE_ACTIVE) {
		/*active*/
		if (aw20108->operating_mode == OP_MODE_POWER_OFF) {
			aw20108_hw_reset(aw20108);
			aw20108_led_init(aw20108);
			aw20108->operating_mode = OP_MODE_ACTIVE;
		} else if (aw20108->operating_mode == OP_MODE_STAND_BY) {
			aw20108_led_init(aw20108);
			aw20108->operating_mode = OP_MODE_ACTIVE;
		}
	} else if (val == OP_MODE_STAND_BY) {
		/*stand-by*/
		if (aw20108->operating_mode == OP_MODE_POWER_OFF) {
			aw20108_hw_reset(aw20108);
			aw20108_led_init(aw20108);
			aw20108->operating_mode = OP_MODE_STAND_BY;
		} else if (aw20108->operating_mode == OP_MODE_ACTIVE) {
			aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE0);
			aw20108_i2c_write_bits(aw20108, REG_WORK_MODE, BIT_SLPCR_SLEEP_MASK, BIT_SLPCR_SLEEP_ENABLE);
			aw20108->operating_mode = OP_MODE_STAND_BY;
		}
	} else if (val == OP_MODE_POWER_OFF) {
		/*shut down*/
		aw20108_hw_off(aw20108);
		aw20108->operating_mode = OP_MODE_POWER_OFF;
	}

	return len;
}

static ssize_t aw20108_effect_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	ssize_t len = 0;
#if defined(AW20108_BIN_CONFIG) || defined(AW20108_ARRAY_CONFIG)
	unsigned int i;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
#endif

#if defined(AW20108_BIN_CONFIG)
	for (i = 0; i < sizeof(aw20108_cfg_name) / AW20108_CFG_NAME_MAX; i++) {
		len += snprintf(buf + len, PAGE_SIZE - len,
				"cfg[%x] = %s\n", i, aw20108_cfg_name[i]);
	}
	len += snprintf(buf + len, PAGE_SIZE - len,
			"current cfg = %s\n", aw20108_cfg_name[aw20108->effect]);
#elif defined(AW20108_ARRAY_CONFIG)
	for (i = 0; i < sizeof(aw20108_cfg_array) / sizeof(struct aw20108_cfg);
			i++) {
		len += snprintf(buf + len, PAGE_SIZE - len,
				"cfg[%x] = %pf\n", i, aw20108_cfg_array[i].p);
	}
	len += snprintf(buf + len, PAGE_SIZE - len,
			"current cfg = %pf\n",
				aw20108_cfg_array[aw20108->effect].p);
#else
#endif

	return len;
}

static ssize_t aw20108_effect_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[1];
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	sscanf(buf, "%x", &databuf[0]);
	aw20108->effect = databuf[0];
#if defined(AW20108_BIN_CONFIG)
	aw20108_cfg_update(aw20108);
#elif defined(AW20108_ARRAY_CONFIG)
	aw20108_cfg_update_array(aw20108);
#else
#endif

	return len;
}

static ssize_t aw20108_imax_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[1];
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	sscanf(buf, "%x", &databuf[0]);
	aw20108->imax = databuf[0];
	LOG_INFO("%s: imax %d opMode %d\n", __func__, aw20108->imax, aw20108->operating_mode);

	if (aw20108->imax > 0xF)
		aw20108->imax = 0xF;

	aw20108_imax_cfg(aw20108, aw20108->imax);

	return len;
}

static ssize_t aw20108_imax_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	ssize_t len = 0;
	unsigned int i;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	for (i = 0; i < sizeof(aw20108_imax_name) /
			AW20108_IMAX_NAME_MAX; i++) {
		len += snprintf(buf + len, PAGE_SIZE - len,
				"imax[%x] = %s\n", i, aw20108_imax_name[i]);
	}
	len += snprintf(buf + len, PAGE_SIZE - len,
			"current id = 0x%02x, imax = %s\n", aw20108->imax,
			aw20108_imax_name[aw20108->imax]);

	return len;
}

static ssize_t aw20108_always_on_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	LOG_INFO("%s aw20108->always_on:%d\n", __func__, aw20108->always_on);

	return sprintf(buf, "%d\n", aw20108->always_on);
}

static ssize_t aw20108_always_on_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	unsigned int val;

	sscanf(buf, "%d", &val);

	LOG_INFO("%s val:%d\n", __func__, val);

	aw20108->always_on = val;

	return len;
}

static ssize_t aw20108_rgbcolor_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[2] = { 0, 0 };
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	if (sscanf(buf, "%x %x", &databuf[0], &databuf[1]) == 2) {
		aw20108_i2c_write(aw20108, 0xF0, 0xC1);

		aw20108->rgbcolor = (databuf[1] & 0x00ff0000) >> 16;
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, databuf[0] * 3, aw20108->rgbcolor);

		aw20108->rgbcolor = (databuf[1] & 0x0000ff00) >> 8;
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, databuf[0] * 3 + 1,
				aw20108->rgbcolor);

		aw20108->rgbcolor = (databuf[1] & 0x000000ff);
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, databuf[0] * 3 + 2,
				aw20108->rgbcolor);
	}

	return len;
}

static ssize_t aw20108_rgbbrightness_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[2] = { 0, 0 };
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	if (sscanf(buf, "%x %x", &databuf[0], &databuf[1]) == 2) {
		aw20108_i2c_write(aw20108, 0xF0, 0xC2);
		aw20108->rgbbrightness = (databuf[1] & 0x00ff0000) >> 16;
		aw20108_i2c_write(aw20108, databuf[0] * 3,
				aw20108->rgbbrightness);

		aw20108->rgbbrightness = (databuf[1] & 0x0000ff00) >> 8;
		aw20108_i2c_write(aw20108, databuf[0] * 3 + 1,
				aw20108->rgbbrightness);

		aw20108->rgbbrightness = (databuf[1] & 0x000000ff);
		aw20108_i2c_write(aw20108, databuf[0] * 3 + 2,
				aw20108->rgbbrightness);
	}

	return len;
}

static ssize_t aw20108_allrgbcolor_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[1];
	unsigned int i;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	sscanf(buf, "%x", &databuf[0]);
	aw20108->rgbcolor = databuf[0];
	/*Set pag 1 DIM0-DIM35 */
	aw20108_i2c_write(aw20108, 0xF0, 0xC1);
	for (i = 0; i < AW20108_REG_NUM_PAG1; i += 3) {
		aw20108->rgbcolor = (databuf[0] & 0x00ff0000) >> 16;
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, i, aw20108->rgbcolor);

		aw20108->rgbcolor = (databuf[0] & 0x0000ff00) >> 8;
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, i + 1, aw20108->rgbcolor);

		aw20108->rgbcolor = (databuf[0] & 0x000000ff);
		aw20108->rgbcolor = (aw20108->rgbcolor * 64) / 256;
		aw20108_i2c_write(aw20108, i + 2, aw20108->rgbcolor);
		LOG_DBG("%s: addr:0x%02x, data:0x%02x\n", __func__, i,
				aw20108->rgbcolor);
	}

	return len;
}

static ssize_t aw20108_allrgbbrightness_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	unsigned int databuf[2];
	unsigned int i;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);

	sscanf(buf, "%x", &databuf[0]);
	/*Set pag 2 PAD0-PAD35 */
	aw20108_i2c_write(aw20108, 0xF0, 0xC2);
	for (i = 0; i < AW20108_REG_NUM_PAG2; i += 3) {
		aw20108->rgbbrightness = (databuf[0] & 0x00ff0000) >> 16;
		aw20108_i2c_write(aw20108, i, aw20108->rgbbrightness);

		aw20108->rgbbrightness = (databuf[0] & 0x0000ff00) >> 8;
		aw20108_i2c_write(aw20108, i + 1, aw20108->rgbbrightness);

		aw20108->rgbbrightness = (databuf[0] & 0x000000ff);
		aw20108_i2c_write(aw20108, i + 2, aw20108->rgbbrightness);
		LOG_DBG("%s: addr:0x%02x, data:0x%02x\n", __func__, i,
			aw20108->rgbbrightness);
	}

	return len;
}

static ssize_t aw20108_all_white_brightness_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	unsigned int val;
	unsigned int i, num;
	unsigned char brightness[ALL_CHANNEL] = {0};

	sscanf(buf, "%d", &val);
	LOG_INFO("%s: val %d\n", __func__, val);

	for (i = 0; i < aw20108->mapping_channels; i++) {
		num = aw20108->mapping_array[i];
		brightness[num] = (unsigned char)(val & 0xFF);
	}
	if (video_indicator_val) {
		for (i = 0; i < aw20108->extern_channels; i++) {
			num = aw20108->extern_array[i];
			brightness[num] = video_indicator_val;
		}
	}

	aw20108_reg_page_cfg(aw20108, AW20108_REG_PAGE2);
	aw20108_i2c_write_block(aw20108, 0x00, ALL_CHANNEL, brightness); /*led(0-107)*/

	return len;
}

static ssize_t aw20108_i2c_addr_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	unsigned int databuf[2] = {0, 0};

	if (sscanf(buf, "%x", &databuf[0]) == 1)
		aw20108->i2c->addr = (unsigned char)databuf[0];

	return count;
}

static ssize_t aw20108_i2c_addr_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	ssize_t len = 0;

	len += snprintf(buf+len, PAGE_SIZE-len,
			"i2c_addr=0x%02x \n", aw20108->i2c->addr);

	return len;
}

static ssize_t aw20108_dev_color_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	LOG_INFO("%s\n", __func__);

	return sprintf(buf, "%s\n", dev_color);
}

static ssize_t aw20108_dev_color_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw20108 *aw20108 = container_of(led_cdev, struct aw20108, cdev);
	char tmp[32];
	size_t copy_len;
	int color_type = -1;

	LOG_INFO("%s: len=%zd opMode %d\n", __func__, len, aw20108->operating_mode);

	copy_len = min_t(size_t, len, sizeof(tmp) - 1);
	memcpy(tmp, buf, copy_len);
	tmp[copy_len] = '\0';

	while (copy_len > 0 && (tmp[copy_len - 1] == '\n' ||
				tmp[copy_len - 1] == '\r' ||
				tmp[copy_len - 1] == ' '))
		tmp[--copy_len] = '\0';

	if (copy_len == 0) {
		LOG_INFO("%s: empty color, ignore\n", __func__);
		return len;
	}

	if (strncasecmp(tmp, "WHITE", 5) == 0)
		color_type = COLOR_WHITE;
	else if (strncasecmp(tmp, "BLACK", 5) == 0)
		color_type = COLOR_BLACK;
	else if (strncasecmp(tmp, "PINK", 4) == 0)
		color_type = COLOR_PINK;
	else if (strncasecmp(tmp, "GREEN", 5) == 0)
		color_type = COLOR_GREEN;

	memset(dev_color, 0, sizeof(dev_color));
	strscpy(dev_color, tmp, sizeof(dev_color));

	aw20108_update_current_config(aw20108, color_type);

	LOG_INFO("%s: dev_color -> %s (opMode %d)\n",
		 __func__, dev_color, aw20108->operating_mode);

	return len;
}

static DEVICE_ATTR(reg, S_IWUSR | S_IRUGO, aw20108_reg_show,
		aw20108_reg_store);
static DEVICE_ATTR(hwen, S_IWUSR | S_IRUGO, aw20108_hwen_show,
		aw20108_hwen_store);
static DEVICE_ATTR(effect, S_IWUSR | S_IRUGO, aw20108_effect_show,
		aw20108_effect_store);
static DEVICE_ATTR(imax, S_IWUSR | S_IRUGO, aw20108_imax_show,
		aw20108_imax_store);
static DEVICE_ATTR(operating_mode, S_IWUSR | S_IRUGO, aw20108_operating_mode_show,
		aw20108_operating_mode_store);
static DEVICE_ATTR(always_on, S_IWUSR | S_IRUGO, aw20108_always_on_show,
		aw20108_always_on_store);
static DEVICE_ATTR(rgbcolor, S_IWUSR | S_IRUGO, NULL,
		aw20108_rgbcolor_store);
static DEVICE_ATTR(rgbbrightness, S_IWUSR | S_IRUGO, NULL,
		aw20108_rgbbrightness_store);
static DEVICE_ATTR(allrgbcolor, S_IWUSR | S_IRUGO, NULL,
		aw20108_allrgbcolor_store);
static DEVICE_ATTR(allrgbbrightness, S_IWUSR | S_IRUGO, NULL,
		aw20108_allrgbbrightness_store);
static DEVICE_ATTR(i2c_addr, S_IWUSR | S_IRUGO,
		aw20108_i2c_addr_show, aw20108_i2c_addr_store);
static DEVICE_ATTR(frame_brightness, S_IWUSR | S_IRUGO, NULL,
		aw20108_frame_brightness_store);
static DEVICE_ATTR(single_brightness, S_IWUSR | S_IRUGO, NULL,
		aw20108_single_brightness_store);
static DEVICE_ATTR(dev_color, S_IWUSR | S_IRUGO, aw20108_dev_color_show,
		aw20108_dev_color_store);
static DEVICE_ATTR(vendor, S_IRUGO, aw20108_vendor_show,
		NULL);
static DEVICE_ATTR(light_id_info, S_IWUSR, NULL,
		aw20108_light_id_info_store);
static DEVICE_ATTR(factory_test, S_IWUSR | S_IRUGO, aw20108_factory_test_show,
		aw20108_factory_test_store);
static DEVICE_ATTR(all_white_brightness, S_IWUSR | S_IRUGO, NULL,
		aw20108_all_white_brightness_store);
static DEVICE_ATTR(factory_debug, S_IWUSR | S_IRUGO, aw20108_factory_debug_show,
		aw20108_factory_debug_store);

static struct attribute *aw20108_attributes[] = {
	&dev_attr_reg.attr,
	&dev_attr_hwen.attr,
	&dev_attr_effect.attr,
	&dev_attr_imax.attr,
	&dev_attr_operating_mode.attr,
	&dev_attr_always_on.attr,
	&dev_attr_rgbcolor.attr,
	&dev_attr_allrgbcolor.attr,
	&dev_attr_rgbbrightness.attr,
	&dev_attr_allrgbbrightness.attr,
	&dev_attr_i2c_addr.attr,
	&dev_attr_frame_brightness.attr,
	&dev_attr_single_brightness.attr,
	&dev_attr_dev_color.attr,
	&dev_attr_vendor.attr,
	&dev_attr_light_id_info.attr,
	&dev_attr_factory_test.attr,
	&dev_attr_all_white_brightness.attr,
	&dev_attr_factory_debug.attr,
	NULL
};

static struct attribute_group aw20108_attribute_group = {
	.attrs = aw20108_attributes
};

/*****************************************************
 *
 * led fops
 *
 *****************************************************/
/* Modify fops to meet the HAL layer request
static struct file_operations fops = {
	.owner = THIS_MODULE,
	.read = aw20108_file_read,
	.write = aw20108_file_write,
	.unlocked_ioctl = aw20108_file_unlocked_ioctl,
	.open = aw20108_file_open,
	.release = aw20108_file_release,
};

static struct miscdevice aw20108_led_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = AW20108_LED_NAME,
	.fops = &fops,
};

static int aw20108_file_open(struct inode *inode, struct file *file)
{
	if (!try_module_get(THIS_MODULE))
		return -ENODEV;

	file->private_data = (void *)g_aw20108;

	return 0;
}

static int aw20108_file_release(struct inode *inode, struct file *file)
{
	file->private_data = (void *)NULL;

	module_put(THIS_MODULE);

	return 0;
}

static long aw20108_file_unlocked_ioctl(struct file *file,
		unsigned int cmd, unsigned long arg)
{
	struct aw20108 *aw20108 = (struct aw20108 *)file->private_data;
	int ret = 0;

	dev_info(aw20108->dev, "%s: cmd=0x%x, arg=0x%lx\n",
			__func__, cmd, arg);

	mutex_lock(&aw20108->cfg_lock);

	if (_IOC_TYPE(cmd) != AW20108_LED_IOCTL_MAGIC) {
		dev_err(aw20108->dev, "%s: cmd magic err\n", __func__);
		return -EINVAL;
	}

	switch (cmd) {
	default:
		dev_err(aw20108->dev, "%s, unknown cmd\n", __func__);
		break;
	}

	mutex_unlock(&aw20108->cfg_lock);

	return ret;
}

static ssize_t aw20108_file_read(struct file *filp, char *buff,
		size_t len, loff_t *offset)
{
	struct aw20108 *aw20108 = (struct aw20108 *)filp->private_data;
	int ret = 0;
	int i = 0;
	unsigned char *pbuff = NULL;

	dev_info(aw20108->dev, "%s: len=%zu\n", __func__, len);

	mutex_lock(&aw20108->cfg_lock);
	switch (aw20108->fileops.cmd) {
	case AW20108_LED_CMD_READ_REG:
		pbuff = (unsigned char *)kzalloc(len, GFP_KERNEL);
		if (pbuff != NULL) {
			aw20108->i2c->addr = aw20108->fileops.i2c_addr;
			aw20108_i2c_reads(aw20108, aw20108->fileops.reg,
					pbuff, len);
			for (i = 0; i < len; i++) {
				dev_info(aw20108->dev,
						"%s: dev[0x%02x], reg[0x%02x]=0x%02x\n",
						__func__, aw20108->i2c->addr,
				aw20108->fileops.reg+i, pbuff[i]);
			}
			ret = copy_to_user(buff, pbuff, len);
			if (ret)
				dev_err(aw20108->dev,
						"%s: copy to user fail\n", __func__);
			kfree(pbuff);
		} else {
			dev_err(aw20108->dev,
					"%s: alloc memory fail\n", __func__);
		}
		break;
	default:
		dev_err(aw20108->dev, "%s, unknown cmd %d \n",
				__func__, aw20108->fileops.cmd);
		break;
	}

	mutex_unlock(&aw20108->cfg_lock);

	return len;
}

static ssize_t aw20108_file_write(struct file *filp,
		const char *buff, size_t len, loff_t *off)
{
	struct aw20108 *aw20108 = (struct aw20108 *)filp->private_data;
	int ret = 0;
	unsigned char *pbuff = NULL;

	pbuff = (unsigned char *)kzalloc(len, GFP_KERNEL);
	if (pbuff == NULL) {
		dev_err(aw20108->dev, "%s: alloc memory fail\n", __func__);
	return len;
	}

	ret = copy_from_user(pbuff, buff, len);
	if (ret) {
		dev_err(aw20108->dev, "%s: copy from user fail\n", __func__);
		return len;
	}

	mutex_lock(&aw20108->cfg_lock);
	aw20108->fileops.cmd = pbuff[0];
	switch (aw20108->fileops.cmd) {
	case AW20108_LED_CMD_READ_REG:
		if (len == AW20108_LED_FOPS_CMD_LEN) {
			aw20108->i2c->addr = pbuff[1];
			aw20108->fileops.i2c_addr = pbuff[1];
			aw20108->fileops.reg = pbuff[2];
		} else {
			dev_err(aw20108->dev, "%s: read cmd len %zu err\n",
					__func__, len);
		}
		break;
	case AW20108_LED_CMD_WRITE_REG:
		if (len > AW20108_LED_FOPS_CMD_LEN) {
			aw20108->i2c->addr = pbuff[1];
			aw20108->fileops.i2c_addr = pbuff[1];
			aw20108_i2c_writes(aw20108, pbuff[2],
					&pbuff[3], (len-3));
		} else {
			dev_err(aw20108->dev, "%s: read cmd len %zu err\n",
					__func__, len);
		}
		break;
	default:
		dev_err(aw20108->dev, "%s, unknown cmd %d \n",
				__func__, aw20108->fileops.cmd);
		break;
	}

	mutex_unlock(&aw20108->cfg_lock);
	if (pbuff != NULL)
		kfree(pbuff);

	return len;
}
*/

/******************************************************
 *
 * led class dev
 *
 ******************************************************/
static int aw20108_parse_led_cdev(struct aw20108 *aw20108,
		struct device_node *np)
{
	struct device_node *temp;
	int ret = -1;

	for_each_child_of_node(np, temp) {
		ret = of_property_read_string(temp, "aw20108,name",
				&aw20108->cdev.name);
		if (ret < 0) {
			LOG_ERR("%s: Failure reading led name, ret = %d\n", __func__, ret);
			goto free_pdata;
		}
		ret = of_property_read_u32(temp, "aw20108,imax",
				&aw20108->imax);
		if (ret < 0) {
			LOG_ERR("%s: Failure reading imax, ret = %d\n", __func__, ret);
			goto free_pdata;
		}
		ret = of_property_read_u32(temp, "aw20108,brightness",
				&aw20108->cdev.brightness);
		if (ret < 0) {
			LOG_ERR("%s: Failure reading brightness, ret = %d\n", __func__, ret);
			goto free_pdata;
		}
		ret = of_property_read_u32(temp, "aw20108,max_brightness",
				&aw20108->cdev.max_brightness);
		if (ret < 0) {
			LOG_ERR("%s: Failure reading max brightness, ret = %d\n", __func__, ret);
			goto free_pdata;
		}
		/*Read mapping */
		aw20108->mapping_channels = of_property_count_u32_elems(temp, "aw20108,mapping_array");
		if (aw20108->mapping_channels < 0) {
			ret = -EINVAL;
			LOG_ERR("%s: Failure reading aw20108,mapping_array @ %d(%d)\n", __func__, aw20108->mapping_channels, ret);
			goto free_pdata;
		}
		aw20108->mapping_array = kmalloc_array(aw20108->mapping_channels, sizeof(u32), GFP_KERNEL);
		if (aw20108->mapping_array == NULL) {
			LOG_ERR("%s: Failure to malloc array\n", __func__);
			ret = -EINVAL;
			goto free_pdata;
		}
		ret = of_property_read_u32_array(temp, "aw20108,mapping_array", aw20108->mapping_array, aw20108->mapping_channels);
		if (ret) {
			LOG_ERR("%s: Failure get aw20108,mapping_array, ret = %d\n", __func__, ret);
			ret = -EINVAL;
			goto free_pdata;
		}
		LOG_INFO("%s: mapping_channels @%d\n", __func__, aw20108->mapping_channels);
		aw20108->extern_channels = of_property_count_u32_elems(temp, "aw20108,extern_mapping_array");
		if (aw20108->extern_channels > 0) {
			aw20108->extern_array = kmalloc_array(aw20108->extern_channels, sizeof(u32), GFP_KERNEL);
			if (aw20108->extern_array == NULL) {
				LOG_ERR("%s: Failure to malloc extern_array\n", __func__);
				ret = -EINVAL;
				goto free_pdata;
			}
			ret = of_property_read_u32_array(temp, "aw20108,extern_mapping_array", aw20108->extern_array, aw20108->extern_channels);
			if (ret) {
				ret = -EINVAL;
				LOG_ERR("%s: Failure get aw20108,extern_mapping_array, ret = %d\n", __func__, ret);
				goto free_pdata;
			}
			LOG_INFO("%s: extern_channels @%d\n", __func__, aw20108->extern_channels);
		} else {
			aw20108->extern_channels = 0;
		}
	}

	aw20108_update_current_config(aw20108, AW20108_BLACK_IMAX);

	/* aw20108_led_init(aw20108); */
	INIT_WORK(&aw20108->brightness_work, aw20108_brightness_work);
	aw20108->cdev.brightness_set = aw20108_set_brightness;
	ret = led_classdev_register(aw20108->dev, &aw20108->cdev);
	if (ret) {
		LOG_ERR("%s: unable to register led ret=%d\n", __func__, ret);
		goto free_pdata;
	}
	ret = sysfs_create_group(&aw20108->cdev.dev->kobj,
			&aw20108_attribute_group);
	if (ret) {
		LOG_ERR("%s: led sysfs ret: %d\n", __func__, ret);
		goto free_class;
	}

	ret = misc_register(&led_strips_dev);
	if (ret) {
		LOG_ERR("%s: misc fail: %d\n", __func__, ret);
		goto free_sysfs;
	}

	return 0;

free_sysfs:
	sysfs_remove_group(&aw20108->cdev.dev->kobj, &aw20108_attribute_group);
free_class:
	led_classdev_unregister(&aw20108->cdev);
free_pdata:
	if (aw20108->mapping_array)
		kfree(aw20108->mapping_array);
	if (aw20108->extern_array)
		kfree(aw20108->extern_array);
	return ret;
}

/******************************************************
 *
 * i2c driver
 *
 ******************************************************/
static int aw20108_i2c_probe(struct i2c_client *i2c,
		const struct i2c_device_id *id)
{
	struct aw20108 *aw20108;
	struct device_node *np = i2c->dev.of_node;
	size_t requested_size = sizeof(struct mmap_buf_format) * LED_MMAP_BUF_SUM;
	struct mmap_buf_format *temp;
	int i, ret;
	int irq_flags;

	LOG_INFO("%s\n", __func__);

	if (!i2c_check_functionality(i2c->adapter, I2C_FUNC_I2C)) {
		LOG_ERR("check_functionality failed\n");
		return -EIO;
	}

	aw20108 = devm_kzalloc(&i2c->dev, sizeof(struct aw20108), GFP_KERNEL);
	if (aw20108 == NULL)
		return -ENOMEM;

	aw20108->dev = &i2c->dev;
	aw20108->i2c = i2c;

	i2c_set_clientdata(i2c, aw20108);

	mutex_init(&aw20108->cfg_lock);
	aw20108->mapping_array = NULL;
	aw20108->extern_array = NULL;
	aw20108->current_factory_test_type = FACTORY_TEST_NONE;

	/* aw20108 rst & int */
	if (np) {
		ret = aw20108_parse_dt(&i2c->dev, aw20108, np);
		if (ret) {
			LOG_ERR("%s: failed to parse device tree node\n", __func__);
			goto err_parse_dt;
		}
	} else {
		aw20108->reset_gpio = -1;
		aw20108->irq_gpio = -1;
	}

	if (gpio_is_valid(aw20108->reset_gpio)) {
		ret = devm_gpio_request_one(&i2c->dev, aw20108->reset_gpio,
				GPIOF_OUT_INIT_LOW, "aw20108_rst");
		if (ret) {
			LOG_ERR("%s: rst request failed\n", __func__);
			goto err_parse_dt;
		}
	}

	if (gpio_is_valid(aw20108->irq_gpio)) {
		ret = devm_gpio_request_one(&i2c->dev, aw20108->irq_gpio,
				GPIOF_DIR_IN, "aw20108_int");
		if (ret) {
			LOG_ERR("%s: int request failed\n", __func__);
			goto err_parse_dt;
		}
	}

	/* hardware reset */
	aw20108_hw_reset(aw20108);

	/* aw20108 chip id */
	ret = aw20108_read_chipid(aw20108);
	if (ret < 0) {
		LOG_ERR("%s: aw20108_read_chipid failed ret=%d\n", __func__, ret);
		goto err_parse_dt;
	}

	/* aw22xxx irq */
	if (gpio_is_valid(aw20108->irq_gpio) &&
			!(aw20108->flags & AW20108_FLAG_SKIP_INTERRUPTS)) {
		/* register irq handler */
		irq_flags = IRQF_TRIGGER_FALLING | IRQF_ONESHOT;
		ret = devm_request_threaded_irq(&i2c->dev,
				gpio_to_irq(aw20108->irq_gpio),
				NULL, aw20108_irq, irq_flags,
				"aw20108", aw20108);
		if (ret != 0) {
			LOG_ERR("%s: failed to request IRQ %d: %d\n",
					__func__, gpio_to_irq(aw20108->irq_gpio), ret);
			goto err_parse_dt;
		}
	} else {
		LOG_INFO("%s skipping IRQ registration\n", __func__);
		/* disable feature support if gpio was invalid */
		aw20108->flags |= AW20108_FLAG_SKIP_INTERRUPTS;
	}

	dev_set_drvdata(&i2c->dev, aw20108);
	g_aw20108 = aw20108;
	ret = aw20108_parse_led_cdev(aw20108, np);
	if (ret < 0) {
		LOG_ERR("%s error creating led class dev\n", __func__);
		goto err_sysfs;
	}

	aw20108->mmap_size = PAGE_ALIGN(requested_size);
	aw20108->start_buf = vmalloc_user(aw20108->mmap_size);
	if (!aw20108->start_buf) {
		LOG_ERR("%s error vmalloc with %zu\n", __func__, aw20108->mmap_size);
		goto err_sysfs;
	}
	LOG_INFO("%s start_buf %p mmap_size %zu(%zu)\n", __func__, aw20108->start_buf, aw20108->mmap_size, sizeof(struct mmap_buf_format));
	memset(aw20108->start_buf, 0, aw20108->mmap_size);
	temp = aw20108->start_buf;
	for (i = 1; i < LED_MMAP_BUF_SUM; i++) {
		temp->kernel_next = (aw20108->start_buf + i);
		temp = temp->kernel_next;
	}
	temp->kernel_next = aw20108->start_buf;
	temp = aw20108->start_buf;
	for (i = 0; i < LED_MMAP_BUF_SUM; i++) {
		temp->bit = i;
		temp->status = MMAP_BUF_DATA_INVALID;
		temp = temp->kernel_next;
	}
	temp = aw20108->start_buf;
	for (i = 0; i < LED_MMAP_BUF_SUM; i++) {
		LOG_INFO("IdxBuf@%d:%p status 0x%X next@%d:%p 0x%X\n",
			temp->bit, temp, temp->status,
			temp->kernel_next->bit, temp->kernel_next, temp->kernel_next->status);
		temp = temp->kernel_next;
	}

	LOG_INFO("%s leds_workqueue\n", __func__);
	aw20108->leds_workqueue = create_singlethread_workqueue("leds_wq");
	if (!aw20108->leds_workqueue) {
		LOG_ERR("%s create leds workqueue fail\n", __func__);
	} else {
		LOG_INFO("%s create work\n", __func__);
		INIT_WORK(&aw20108->leds_effect_work, aw20108_leds_effect_work);
		INIT_DELAYED_WORK(&aw20108->factory_lamps_work, aw20108_lamps_effect_work);
	}

	aw20108_hw_off(aw20108);
	aw20108->operating_mode = OP_MODE_POWER_OFF;
	aw20108->always_on = 0;

	init_completion(&aw20108->completion);

	LOG_INFO("%s probe completed successfully!\n", __func__);

	return 0;

err_sysfs:
	if (gpio_is_valid(aw20108->irq_gpio))
		devm_free_irq(&i2c->dev, gpio_to_irq(aw20108->irq_gpio), aw20108);
err_parse_dt:
	devm_kfree(&i2c->dev, aw20108);
	aw20108 = NULL;

	return ret;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
static void aw20108_i2c_remove(struct i2c_client *i2c)
#else
static int aw20108_i2c_remove(struct i2c_client *i2c)
#endif
{
	struct aw20108 *aw20108 = i2c_get_clientdata(i2c);

	LOG_INFO("%s\n", __func__);

	aw20108_hw_off(aw20108);

	if (aw20108->start_buf) {
		vfree(aw20108->start_buf);
		aw20108->start_buf = NULL;
	}

	sysfs_remove_group(&aw20108->cdev.dev->kobj, &aw20108_attribute_group);
	led_classdev_unregister(&aw20108->cdev);

	if (gpio_is_valid(aw20108->irq_gpio))
		devm_free_irq(&i2c->dev, gpio_to_irq(aw20108->irq_gpio), aw20108);

	if (aw20108->mapping_array)
		kfree(aw20108->mapping_array);
	if (aw20108->extern_array)
		kfree(aw20108->extern_array);

	devm_kfree(&i2c->dev, aw20108);
	aw20108 = NULL;

	LOG_INFO("%s End\n", __func__);

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 1, 0)
	return 0;
#endif
}

static const struct i2c_device_id aw20108_i2c_id[] = {
	{AW20108_I2C_NAME, 0},
	{}
};

MODULE_DEVICE_TABLE(i2c, aw20108_i2c_id);

static const struct of_device_id aw20108_dt_match[] = {
	{.compatible = "awinic,aw20108_led"},
	{},
};

static struct i2c_driver aw20108_i2c_driver = {
	.driver = {
		.name = AW20108_I2C_NAME,
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(aw20108_dt_match),
	},
	.probe = aw20108_i2c_probe,
	.remove = aw20108_i2c_remove,
	.id_table = aw20108_i2c_id,
};

static int __init aw20108_i2c_init(void)
{
	int ret = 0;

	LOG_INFO("aw20108 driver version %s\n", AW20108_DRIVER_VERSION);

	ret = i2c_add_driver(&aw20108_i2c_driver);
	if (ret) {
		LOG_ERR("fail to add aw20108 device into i2c\n");
		return ret;
	}
	return 0;
}

module_init(aw20108_i2c_init);

static void __exit aw20108_i2c_exit(void)
{
	i2c_del_driver(&aw20108_i2c_driver);
}

module_exit(aw20108_i2c_exit);

MODULE_DESCRIPTION("AW20108 LED Driver");
MODULE_LICENSE("GPL v2");
