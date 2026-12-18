/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Willsemi Co. Ltd.
 *
 * Regulator driver for the seven channel camera LDO PMIC used on this board.
 * Two pin compatible parts are supported, the SGM38120 and the ET5917; they
 * only differ in the chip id they report and in their output voltage grid, see
 * camera7ldo_chips[] below.
 *
 * Which part is fitted is decided by the chip id, never by the device tree.
 *
 * Several of these chips can be fitted at once. The device tree can label each
 * one through the optional "ldo-label" property (or the older "ldo-type"), and
 * that label is printed in front of every message this driver emits, so two
 * identical parts can be told apart in the log.
 */

#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>
#include <linux/kernel.h>

#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

#define CAMERA7LDO_DEVICE_D1                0x00
#define CAMERA7LDO_DEVICE_D2                0x01
#define CAMERA7LDO_ILIM                     0x02
#define CAMERA7LDO_LDO_EN                   0x03

#define CAMERA7LDO_LDO1_VOUT                0x04
#define CAMERA7LDO_LDO2_VOUT                0x05
#define CAMERA7LDO_LDO3_VOUT                0x06
#define CAMERA7LDO_LDO4_VOUT                0x07
#define CAMERA7LDO_LDO5_VOUT                0x08
#define CAMERA7LDO_LDO6_VOUT                0x09
#define CAMERA7LDO_LDO7_VOUT                0x0a

#define CAMERA7LDO_LDO1_LDO2_SEQ            0x0b
#define CAMERA7LDO_LDO3_LDO4_SEQ            0x0c
#define CAMERA7LDO_LDO5_LDO6_SEQ            0x0d
#define CAMERA7LDO_LDO7_SEQ                 0x0e
#define CAMERA7LDO_SEQ_STATUS               0x0f

#define CAMERA7LDO_DISCHARGE_RESISTORS		0x10
#define CAMERA7LDO_RESET					0x11
/*
 * 0x12 is the reprogrammable slave address register. This driver does not move
 * the parts around: each one is talked to on the address its camera7ldo_chips[]
 * entry carries, see camera7ldo_detect_chip().
 */
/* not documented in either datasheet, reserved on both parts */
#define CAMERA7LDO_LDO1234_COMP             0x13
#define CAMERA7LDO_LDO567_COMP              0x14

#define CAMERA7LDO_UVP_INT                  0x15
#define CAMERA7LDO_OCP_INT                  0x16
#define CAMERA7LDO_TSD_UVLO_INT             0x17
#define CAMERA7LDO_UVP_INT_STATUS           0x18
#define CAMERA7LDO_OCP_INT_STATUS           0x19
#define CAMERA7LDO_TSD_UVLO_INT_STATUS      0x1A
#define CAMERA7LDO_SUSD_STATUS              0x1B
#define CAMERA7LDO_UVP_INT_MASK             0x1C
#define CAMERA7LDO_OCP_INT_MASK             0x1D
#define CAMERA7LDO_TSD_UVLO_INT_MASK        0x1E
#define CAMERA7LDO_MAX_REG_NO               0x1F

#define CAMERA7LDO_VSEL_MASK                0xFF
/* the VOUT registers are 8 bit wide, so at most 256 selectors exist */
#define CAMERA7LDO_MAX_VSEL                 256
/* SYS_EN, has to stay set while any LDO is used */
#define CAMERA7LDO_SYS_EN                   BIT(7)

#define DEBUG_NAME		"camera7ldo"
#define DEBUG_MAX_REG_NO	CAMERA7LDO_MAX_REG_NO

enum camera7ldo_regulators {
	CAMERA7LDO_REGULATOR_LDO1 = 0,
	CAMERA7LDO_REGULATOR_LDO2,
	CAMERA7LDO_REGULATOR_LDO3,
	CAMERA7LDO_REGULATOR_LDO4,
	CAMERA7LDO_REGULATOR_LDO5,
	CAMERA7LDO_REGULATOR_LDO6,
	CAMERA7LDO_REGULATOR_LDO7,
	CAMERA7LDO_MAX_REGULATORS,
};

struct reg_value {
	unsigned int reg;
	unsigned int val;
	unsigned int mask;
};

/*
 * Everything that differs between the supported parts. Adding a third one is a
 * new entry here plus its regulator_desc and interrupt register tables, no code
 * change.
 */
struct camera7ldo_chip {
	const char *name;
	/*
	 * The i2c address this part answers on. camera7ldo_detect_chip() writes
	 * it into the i2c client before reading the id, so the address the part
	 * is talked to on comes from here and not from the device tree.
	 */
	unsigned short i2c_addr;
	/* register holding the id, and the value it reports under chip_id_mask */
	unsigned int chip_id_reg;
	unsigned int chip_id_expect;
	unsigned int chip_id_mask;
	/* per part output voltage grid, CAMERA7LDO_MAX_REGULATORS entries */
	const struct regulator_desc *descs;
	size_t n_descs;
	/* per part registers initialized at probe time */
	const struct reg_value *init_regs;
	size_t n_init_regs;
};

struct camera7ldo {
	struct device *dev;
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	const struct camera7ldo_chip *chip;
	/* Per-instance copies with device-tree-specific regulator match names. */
	struct regulator_desc descs[CAMERA7LDO_MAX_REGULATORS];
	/* Optional per-rail input supplies from vin1-supply through vin7-supply. */
	struct regulator *vin[CAMERA7LDO_MAX_REGULATORS];
	/* Instance label from the device tree, or NULL when none is supplied. */
	const char *label;
	unsigned int ldo_vout[CAMERA7LDO_MAX_REGULATORS];
	unsigned int ldo_en;
	/* This instance's own debugfs directory, named after its label. */
	struct dentry *debug_dir;
	/* Register selected by the last debugfs write, dump all until then. */
	unsigned int debug_reg;
	bool debug_reg_valid;
};

static unsigned int debug_en;
module_param(debug_en, uint, 0644);
MODULE_PARM_DESC(debug_en, "debug mask: 0x1 - verbose logs");

#define CAMERA7LDO_DBG_LOG      0x1

/*
 * All logging goes through these so that the instance label is never forgotten.
 * The raw label is used directly and is empty when the device tree gives none.
 */
#define CAMERA7LDO_INFO(c7l, fmt, ...)					\
	dev_info((c7l)->dev, "%s" fmt, (c7l)->label ?: "", ##__VA_ARGS__)

#define CAMERA7LDO_WARN(c7l, fmt, ...)					\
	dev_warn((c7l)->dev, "%s" fmt, (c7l)->label ?: "", ##__VA_ARGS__)

#define CAMERA7LDO_ERR(c7l, fmt, ...)					\
	dev_err((c7l)->dev, "%s" fmt, (c7l)->label ?: "", ##__VA_ARGS__)

#define CAMERA7LDO_DBG(c7l, fmt, ...)					\
	do {								\
		if (debug_en & CAMERA7LDO_DBG_LOG) {			\
			CAMERA7LDO_INFO(c7l, fmt, ##__VA_ARGS__);	\
		}							\
	} while (0)

/* Use the descriptor name to avoid a dependency on a non-exported helper. */
#define CAMERA7LDO_RDEV_DBG(rdev, fmt, ...)				\
	do {								\
		if (debug_en & CAMERA7LDO_DBG_LOG) {			\
			dev_info((rdev)->dev.parent, "%s[%s]" fmt,	\
				 camera7ldo_rdev_label(rdev) ?: "",	\
				 (rdev)->desc->name, ##__VA_ARGS__);	\
		}							\
	} while (0)

#define CAMERA7LDO_RDEV_ERR(rdev, fmt, ...)				\
	dev_err((rdev)->dev.parent, "%s[%s]" fmt,			\
		camera7ldo_rdev_label(rdev) ?: "",		\
		(rdev)->desc->name, ##__VA_ARGS__)

static int camera7ldo_sel_to_uv(const struct regulator_desc *desc,
				unsigned int sel)
{
	return desc->min_uV + desc->uV_step * (sel - desc->linear_min_sel);
}

static int camera7ldo_regulator_set_voltage(struct regulator_dev *rdev,
						    int min_uV, int max_uV,
						    unsigned int *selector);
static int camera7ldo_regulator_enable(struct regulator_dev *rdev);
static int camera7ldo_regulator_disable(struct regulator_dev *rdev);

static const struct regulator_ops camera7ldo_reg_ops = {
	.list_voltage		= regulator_list_voltage_linear,
	.map_voltage		= regulator_map_voltage_linear,
	.get_voltage_sel	= regulator_get_voltage_sel_regmap,
	.set_voltage		= camera7ldo_regulator_set_voltage,
	.set_current_limit	= regulator_set_current_limit_regmap,
	.get_current_limit	= regulator_get_current_limit_regmap,
	.enable			= camera7ldo_regulator_enable,
	.disable		= camera7ldo_regulator_disable,
	.is_enabled		= regulator_is_enabled_regmap,
};

#define CAMERA7LDO_DESC(_id, _match, _min, _max, _step, _vreg, _vmask,		\
	 _ereg, _emask, _enval, _disval, _curr_table, _creg, _cmask, _minsel)	\
	{									\
		.id		= (_id),					\
		.name		= (_match),					\
		.of_match	= of_match_ptr(_match),				\
		.min_uV		= (_min) * 1000,				\
		.uV_step	= (_step) * 1000,			\
		.n_voltages	= (((_max) - (_min)) / (_step) + 1 + _minsel),	\
		.n_current_limits = ARRAY_SIZE(_curr_table),		\
		.regulators_node = of_match_ptr("regulators"),		\
		.type		= REGULATOR_VOLTAGE,			\
		.vsel_reg	= (_vreg),				\
		.vsel_mask	= (_vmask),				\
		.csel_reg	= (_creg),				\
		.csel_mask	= (_cmask),				\
		.enable_reg	= (_ereg),				\
		.enable_mask	= (_emask),				\
		.enable_val     = (_enval),				\
		.disable_val     = (_disval),				\
		.ops		= &camera7ldo_reg_ops,			\
		.curr_table = _curr_table,				\
		.linear_min_sel = _minsel,				\
		.owner		= THIS_MODULE,				\
	}



/*
 * The register each part reports its id in and the value to expect there. Both
 * supported parts happen to use REG0x00, but the address is kept per part so
 * that one which does not still fits camera7ldo_detect_chip().
 *
 * The SGM38120 reports a fixed id, the ET5917 keeps its silicon revision in
 * D[1:0], so only D[7:2] identify the part.
 */

/* SGM38120 */
/* SGM38120 only: forces LDO5 / LDO7 to 1.2V, reset value 0 = VOUT register */
#define SGM38120_EXTRA_VOUT                 0x1F
#define SGM38120_I2C_ADDR                   0x35
#define SGM38120_CHIP_ID_REG                CAMERA7LDO_DEVICE_D1
#define SGM38120_CHIP_ID_EXP                0xD9
#define SGM38120_CHIP_ID_MASK               0xFF

/* ET5917 */
#define ET5917_I2C_ADDR                     0x61
#define ET5917_CHIP_ID_REG                  CAMERA7LDO_DEVICE_D1
#define ET5917_CHIP_ID_EXP                  0x90
#define ET5917_CHIP_ID_MASK                 0xFC




static const unsigned int sgm38120_crtable_ldo12[] = {1150000, 1400000};
static const unsigned int sgm38120_crtable_ldo346[] = {400000, 500000};
static const unsigned int sgm38120_crtable_ldo57[] = {550000, 750000};
/*
 * SGM38120, REG0x04..REG0x0A:
 *	LDO1/LDO2 = (504 + 8 * d) mV, d = 0x03..0x7D -> 528..1504mV
 *	LDO3~LDO7 = (1504 + 8 * d) mV, d = 0x00..0xFF -> 1504..3544mV
 */
static const struct regulator_desc sgm38120_reg[] = {
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO1, "CAM7LDO_LDO1", 528, 1504, 8,
		     CAMERA7LDO_LDO1_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(0),
			 BIT(0), 0,	sgm38120_crtable_ldo12, CAMERA7LDO_ILIM, BIT(0), 3),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO2, "CAM7LDO_LDO2", 528, 1504, 8,
		     CAMERA7LDO_LDO2_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(1),
			 BIT(1), 0, sgm38120_crtable_ldo12, CAMERA7LDO_ILIM, BIT(1), 3),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO3, "CAM7LDO_LDO3", 1504, 3544, 8,
		     CAMERA7LDO_LDO3_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(2),
			 BIT(2), 0, sgm38120_crtable_ldo346, CAMERA7LDO_ILIM, BIT(2), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO4, "CAM7LDO_LDO4", 1504, 3544, 8,
		     CAMERA7LDO_LDO4_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(3),
			 BIT(3), 0, sgm38120_crtable_ldo346, CAMERA7LDO_ILIM, BIT(3), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO5, "CAM7LDO_LDO5", 1504, 3544, 8,
		     CAMERA7LDO_LDO5_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(4),
			 BIT(4), 0, sgm38120_crtable_ldo57, CAMERA7LDO_ILIM, BIT(4), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO6, "CAM7LDO_LDO6", 1504, 3544, 8,
		     CAMERA7LDO_LDO6_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(5),
			 BIT(5), 0, sgm38120_crtable_ldo346, CAMERA7LDO_ILIM, BIT(5), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO7, "CAM7LDO_LDO7", 1504, 3544, 8,
		     CAMERA7LDO_LDO7_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(6),
			 BIT(6), 0, sgm38120_crtable_ldo57, CAMERA7LDO_ILIM, BIT(6), 0),
};
static const struct reg_value sgm38120_init_regs[] = {
	{ CAMERA7LDO_LDO1_VOUT,		0x03, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO2_VOUT,		0x03, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO3_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO4_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO5_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO6_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO7_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_UVP_INT_MASK,		0x00, GENMASK(6, 0) },
	{ CAMERA7LDO_OCP_INT_MASK,		0x00, GENMASK(6, 0) },
	{ CAMERA7LDO_TSD_UVLO_INT_MASK,	0x00, 0xff },
	{ CAMERA7LDO_LDO_EN, CAMERA7LDO_SYS_EN, CAMERA7LDO_SYS_EN },
};


static const unsigned int et5917_crtable_ldo12[] = {1900000, 2500000};
static const unsigned int et5917_crtable_ldo37[] = {750000, 950000};
/*
 * ET5917, 0x04..0x0A:
 *	LDO1/LDO2 = 496 + (d - 61) * 8 mV, d = 61..224 -> 496..1800mV
 *	LDO3~LDO7 = 1372 + d * 8 mV, d = 0x00..0xFF -> 1372..3412mV
 */
static const struct regulator_desc et5917_reg[] = {
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO1, "CAM7LDO_LDO1", 496, 1800, 8,
		     CAMERA7LDO_LDO1_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(0),
			 BIT(0), 0,	et5917_crtable_ldo12, CAMERA7LDO_ILIM, BIT(0), 61),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO2, "CAM7LDO_LDO2", 496, 1800, 8,
		     CAMERA7LDO_LDO2_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(1),
			 BIT(1), 0, et5917_crtable_ldo12, CAMERA7LDO_ILIM, BIT(1), 61),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO3, "CAM7LDO_LDO3", 1372, 3412, 8,
		     CAMERA7LDO_LDO3_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(2),
			 BIT(2), 0, et5917_crtable_ldo37, CAMERA7LDO_ILIM, BIT(2), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO4, "CAM7LDO_LDO4", 1372, 3412, 8,
		     CAMERA7LDO_LDO4_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(3),
			 BIT(3), 0, et5917_crtable_ldo37, CAMERA7LDO_ILIM, BIT(3), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO5, "CAM7LDO_LDO5", 1372, 3412, 8,
		     CAMERA7LDO_LDO5_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(4),
			 BIT(4), 0, et5917_crtable_ldo37, CAMERA7LDO_ILIM, BIT(4), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO6, "CAM7LDO_LDO6", 1372, 3412, 8,
		     CAMERA7LDO_LDO6_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(5),
			 BIT(5), 0, et5917_crtable_ldo37, CAMERA7LDO_ILIM, BIT(5), 0),
	CAMERA7LDO_DESC(CAMERA7LDO_REGULATOR_LDO7, "CAM7LDO_LDO7", 1372, 3412, 8,
		     CAMERA7LDO_LDO7_VOUT, CAMERA7LDO_VSEL_MASK, CAMERA7LDO_LDO_EN, BIT(6),
			 BIT(6), 0, et5917_crtable_ldo37, CAMERA7LDO_ILIM, BIT(6), 0),
};
static const struct reg_value et5917_init_regs[] = {
	{ CAMERA7LDO_LDO1_VOUT,		0x3d, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO2_VOUT,		0x3d, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO3_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO4_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO5_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO6_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_LDO7_VOUT,		0x00, CAMERA7LDO_VSEL_MASK },
	{ CAMERA7LDO_UVP_INT_MASK,		0x00, GENMASK(6, 0) },
	{ CAMERA7LDO_OCP_INT_MASK,		0x00, GENMASK(6, 0) },
	{ CAMERA7LDO_TSD_UVLO_INT_MASK,	0x00, 0xff },
	{ CAMERA7LDO_LDO_EN, CAMERA7LDO_SYS_EN, CAMERA7LDO_SYS_EN },
};

static const struct camera7ldo_chip camera7ldo_chips[] = {
	{ /* CAMERA7LDO_CHIP_SGM38120 */
		.name		= "sgm38120",
		.i2c_addr	= SGM38120_I2C_ADDR,
		.chip_id_reg	= SGM38120_CHIP_ID_REG,
		.chip_id_expect	= SGM38120_CHIP_ID_EXP,
		.chip_id_mask	= SGM38120_CHIP_ID_MASK,
		.descs		= sgm38120_reg,
		.n_descs	= ARRAY_SIZE(sgm38120_reg),
		.init_regs	= sgm38120_init_regs,
		.n_init_regs	= ARRAY_SIZE(sgm38120_init_regs),
	},
	{ /* CAMERA7LDO_CHIP_ET5917 */
		.name		= "et5917",
		.i2c_addr	= ET5917_I2C_ADDR,
		.chip_id_reg	= ET5917_CHIP_ID_REG,
		.chip_id_expect	= ET5917_CHIP_ID_EXP,
		.chip_id_mask	= ET5917_CHIP_ID_MASK,
		.descs		= et5917_reg,
		.n_descs	= ARRAY_SIZE(et5917_reg),
		.init_regs	= et5917_init_regs,
		.n_init_regs	= ARRAY_SIZE(et5917_init_regs),
	}
};

/*
 * The regulator ops only get a regulator_dev, so the label is fetched back out
 * of the driver data the regulator_config carried at registration time.
 */
static inline const char *camera7ldo_rdev_label(struct regulator_dev *rdev)
{
	struct camera7ldo *camera7ldo = rdev_get_drvdata(rdev);

	return camera7ldo ? camera7ldo->label : NULL;
}

/*
 * Align a requested voltage window to the step grid and return the selector to
 * program.
 *
 * A grid point inside [min_uV, max_uV] wins when one exists. Otherwise the
 * alignment is downwards, so the programmed voltage sits below the requested
 * window rather than above it - a [2800000, 2800000]uV request on a
 * 1372 + 8 * d mV grid has no grid point to hit and becomes 2796000uV. This is
 * deliberate: overvolting a camera rail is worse than undervolting it, and
 * consumers that need the window honoured have to read the voltage back.
 *
 * Starting from the floor of min_uV, the only candidate that can still land
 * inside the window is the next selector up, so a single step is enough.
 *
 * The two ends are clamped to what the part can do, so a request below the
 * grid comes back as linear_min_sel and one above it as the last selector.
 */
static unsigned int camera7ldo_uv_to_sel(const struct regulator_desc *desc,
					 int min_uV, int max_uV)
{
	unsigned int min_sel = desc->linear_min_sel;
	unsigned int max_sel = desc->n_voltages - 1;
	unsigned int sel;
	int target = min_uV;

	if (target < desc->min_uV) {
		target = desc->min_uV;
	}

	sel = min_sel + (target - desc->min_uV) / desc->uV_step;
	if (sel >= max_sel) {
		return max_sel;
	}

	/* prefer a grid point inside the requested window if there is one */
	if (camera7ldo_sel_to_uv(desc, sel) < min_uV &&
	    camera7ldo_sel_to_uv(desc, sel + 1) <= max_uV) {
		sel++;
	}

	return sel;
}

/* Compute the step-aligned selector first, then program it. */
static int camera7ldo_regulator_set_voltage(struct regulator_dev *rdev,
						    int min_uV, int max_uV,
						    unsigned int *selector)
{
	const struct regulator_desc *desc = rdev->desc;
	int hw_min = camera7ldo_sel_to_uv(desc, desc->linear_min_sel);
	int hw_max = camera7ldo_sel_to_uv(desc, desc->n_voltages - 1);
	unsigned int sel;
	int uV, ret;

	sel = camera7ldo_uv_to_sel(desc, min_uV, max_uV);
	uV = camera7ldo_sel_to_uv(desc, sel);

	if (min_uV > hw_max || max_uV < hw_min) {
		CAMERA7LDO_RDEV_ERR(rdev,
				    "request [%d, %d]uV out of range [%d, %d]uV, clamped to %duV\n",
				    min_uV, max_uV, hw_min, hw_max, uV);
	}
	CAMERA7LDO_RDEV_DBG(rdev,
			    "set voltage request [%d, %d]uV, aligned %duV (sel 0x%02x)\n",
			    min_uV, max_uV, uV, sel);

	ret = regulator_set_voltage_sel_regmap(rdev, sel);
	if (ret) {
		CAMERA7LDO_RDEV_ERR(rdev, "failed to write vsel 0x%02x: %d\n", sel, ret);
		return ret;
	}

	*selector = sel;

	return 0;
}

static int camera7ldo_regulator_enable(struct regulator_dev *rdev)
{
	struct camera7ldo *camera7ldo = rdev_get_drvdata(rdev);
	struct regulator *vin = camera7ldo->vin[rdev->desc->id];
	int ret;

	CAMERA7LDO_RDEV_DBG(rdev, "enable regulator %s, VIN %s\n",
			    rdev->desc->name, vin ? "configured" : "not configured");

	if (vin) {
		ret = regulator_enable(vin);
		if (ret) {
			return ret;
		}
	}

	ret = regulator_enable_regmap(rdev);
	CAMERA7LDO_RDEV_DBG(rdev, "enable regulator %s result %d\n",
			    rdev->desc->name, ret);
	if (ret && vin) {
		regulator_disable(vin);
	}

	return ret;
}

static int camera7ldo_regulator_disable(struct regulator_dev *rdev)
{
	struct camera7ldo *camera7ldo = rdev_get_drvdata(rdev);
	struct regulator *vin = camera7ldo->vin[rdev->desc->id];
	int ret;

	CAMERA7LDO_RDEV_DBG(rdev, "disable regulator %s, VIN %s\n",
			    rdev->desc->name, vin ? "configured" : "not configured");

	ret = regulator_disable_regmap(rdev);
	if (!ret && vin) {
		regulator_disable(vin);
	}

	return ret;
}

static void camera7ldo_get_optional_vin(struct camera7ldo *camera7ldo)
{
	static const char * const vin_names[] = {
		"vin1", "vin2", "vin3", "vin4", "vin5", "vin6", "vin7" };
	struct regulator *vin;
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(vin_names); i++) {
		vin = devm_regulator_get_optional(camera7ldo->dev, vin_names[i]);
		if (IS_ERR(vin)) {
			ret = PTR_ERR(vin);
			CAMERA7LDO_INFO(camera7ldo,
				       "not get optional %s-supply: %d\n",
				       vin_names[i], ret);
			continue;
		}

		camera7ldo->vin[i] = vin;
	}
}

static const struct regmap_config camera7ldo_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = CAMERA7LDO_MAX_REG_NO,
	.cache_type = REGCACHE_NONE,
};

/*
 * Every instance gets its own directory, so several fitted chips are all
 * reachable:
 *
 *	debugfs/camera7ldo/reg		a chip with no label in the device tree
 *	debugfs/camera7ldo<label>/reg	one directory per labeled chip
 *
 * <label> is the "ldo-label" (or "ldo-type") string appended verbatim, so the
 * device tree decides the separator: ldo-label = "_TELE" gives
 * debugfs/camera7ldo_TELE/reg. There is no shared state between instances, each
 * one creates and removes its own directory.
 */

static int debug_reg_show(struct seq_file *m, void *v)
{
	struct camera7ldo *camera7ldo = m->private;
	unsigned int reg, val;
	int ret;

	if (!camera7ldo) {
		return -EINVAL;
	}

	/*
	 * Which of the two parts is fitted decides how a VOUT code reads back,
	 * and the label says which of several fitted parts this node talks to.
	 */
	seq_printf(m, "chip: %s%s (i2c 0x%02x)\n", camera7ldo->label ?: "",
		   camera7ldo->chip->name, camera7ldo->client->addr);

	if (camera7ldo->debug_reg_valid) {
		reg = camera7ldo->debug_reg;

		ret = regmap_read(camera7ldo->regmap, reg, &val);
		if (ret) {
			seq_printf(m, "0x%02x: read failed (%d)\n", reg, ret);
		} else {
			seq_printf(m, "0x%02x: 0x%02x\n", reg, val);
		}

		return 0;
	}

	/* no register selected yet, dump all of them */
	for (reg = 0; reg <= DEBUG_MAX_REG_NO; reg++) {
		ret = regmap_read(camera7ldo->regmap, reg, &val);
		if (ret) {
			seq_printf(m, "0x%02x: read failed (%d)\n", reg, ret);
		} else {
			seq_printf(m, "0x%02x: 0x%02x\n", reg, val);
		}
	}

	return 0;
}

static int debug_reg_open(struct inode *inode, struct file *file)
{
	return single_open(file, debug_reg_show, inode->i_private);
}

/* "<reg>" selects a register for read, "<reg> <val>" writes it, both hex */
static ssize_t debug_reg_write(struct file *file, const char __user *buf,
				  size_t count, loff_t *ppos)
{
	struct camera7ldo *camera7ldo = file_inode(file)->i_private;
	unsigned int reg, val;
	char kbuf[32];
	int ret;

	if (!camera7ldo) {
		return -EINVAL;
	}

	if (!count || count >= sizeof(kbuf)) {
		return -EINVAL;
	}

	if (copy_from_user(kbuf, buf, count)) {
		return -EFAULT;
	}

	kbuf[count] = '\0';

	ret = sscanf(kbuf, "%x %x", &reg, &val);
	if (ret < 1) {
		CAMERA7LDO_WARN(camera7ldo, "sscanf failed (%d)\n", ret);
		return -EINVAL;
	}

	if (reg > DEBUG_MAX_REG_NO) {
		CAMERA7LDO_WARN(camera7ldo, "reg 0x%x is out of range\n", reg);
		return -EINVAL;
	}

	if (ret == 1) {
		ret = regmap_read(camera7ldo->regmap, reg, &val);
		if (ret) {
			CAMERA7LDO_WARN(camera7ldo, "[%s]read 0x%02x failed (%d)\n",
					camera7ldo->chip->name, reg, ret);
			return ret;
		}
		CAMERA7LDO_INFO(camera7ldo, "[%s]read 0x%02x: 0x%02x\n",
				camera7ldo->chip->name, reg, val);
	} else {
		if (val > 0xff) {
			CAMERA7LDO_WARN(camera7ldo, "val 0x%x is out of range\n", val);
			return -EINVAL;
		}
		ret = regmap_write(camera7ldo->regmap, reg, val);
		if (ret) {
			CAMERA7LDO_WARN(camera7ldo, "[%s]write 0x%02x failed (%d)\n",
					camera7ldo->chip->name, reg, ret);
			return ret;
		}
		CAMERA7LDO_INFO(camera7ldo, "[%s]write 0x%02x: 0x%02x\n",
				camera7ldo->chip->name, reg, val);
	}

	camera7ldo->debug_reg = reg;
	camera7ldo->debug_reg_valid = true;

	return count;
}

static const struct file_operations debug_reg_fops = {
	.owner = THIS_MODULE,
	.open = debug_reg_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
	.write = debug_reg_write,
};

static void register_debugfs(struct camera7ldo *camera7ldo)
{
	const char *name = DEBUG_NAME;

	if (camera7ldo->label) {
		name = devm_kasprintf(camera7ldo->dev, GFP_KERNEL, "%s%s",
				      DEBUG_NAME, camera7ldo->label);
		if (!name) {
			return;
		}
	}

	camera7ldo->debug_dir = debugfs_create_dir(name, NULL);
	if (IS_ERR_OR_NULL(camera7ldo->debug_dir)) {
		camera7ldo->debug_dir = NULL;
		CAMERA7LDO_WARN(camera7ldo, "failed to create debugfs/%s\n", name);
		return;
	}

	if (IS_ERR_OR_NULL(debugfs_create_file("reg", 0644,
					 camera7ldo->debug_dir, camera7ldo,
					 &debug_reg_fops))) {
		CAMERA7LDO_WARN(camera7ldo, "failed to create debugfs/%s/reg\n", name);
		debugfs_remove_recursive(camera7ldo->debug_dir);
		camera7ldo->debug_dir = NULL;
		return;
	}

	CAMERA7LDO_INFO(camera7ldo, "debug node debugfs/%s/reg\n", name);
}

static void unregister_debugfs(struct camera7ldo *camera7ldo)
{
	if (!camera7ldo->debug_dir) {
		return;
	}

	debugfs_remove_recursive(camera7ldo->debug_dir);
	camera7ldo->debug_dir = NULL;
}

static void camera7ldo_reset(struct camera7ldo *camera7ldo)
{
	gpiod_set_value_cansleep(camera7ldo->reset_gpio, 0);	/* set H */
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(camera7ldo->reset_gpio, 1);	/* set L */
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(camera7ldo->reset_gpio, 0);
	usleep_range(10000, 11000);
}

static bool camera7ldo_chip_id_matches(const struct camera7ldo_chip *chip,
					       int id)
{
	return id >= 0 &&
	       ((unsigned int)id & chip->chip_id_mask) == chip->chip_id_expect;
}

static int camera7ldo_detect_chip(struct camera7ldo *camera7ldo)
{
	struct i2c_client *client = camera7ldo->client;
	const unsigned short dt_addr = client->addr;
	const struct camera7ldo_chip *chip;
	int id;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(camera7ldo_chips); i++) {
		chip = &camera7ldo_chips[i];

		/* talk to this candidate on the address it answers on */
		client->addr = chip->i2c_addr;

		id = i2c_smbus_read_byte_data(client, chip->chip_id_reg);
		if (id < 0) {
			CAMERA7LDO_DBG(camera7ldo,
				       "%s: id reg 0x%02x unreadable on 0x%x (%d)\n",
				       chip->name, chip->chip_id_reg, client->addr, id);
			continue;
		}

		if (camera7ldo_chip_id_matches(chip, id)) {
			/* the client keeps this address for the rest of its life */
			camera7ldo->chip = chip;
			CAMERA7LDO_INFO(camera7ldo,
					"%s probe, chip id 0x%02x on i2c 0x%x\n",
					chip->name, id, client->addr);
			if (client->addr != dt_addr) {
				CAMERA7LDO_INFO(camera7ldo,
						"i2c addr 0x%x comes from the chip table, device tree says 0x%x\n",
						client->addr, dt_addr);
			}
			return 0;
		}

		CAMERA7LDO_DBG(camera7ldo,
			       "%s: read ID 0x%02x, expected 0x%02x/0x%02x\n",
			       chip->name, id, chip->chip_id_expect, chip->chip_id_mask);
	}

	client->addr = dt_addr;
	CAMERA7LDO_ERR(camera7ldo, "no supported chip detected\n");
	return -ENODEV;
}

static void camera7ldo_set_label(struct camera7ldo *camera7ldo)
{
	camera7ldo->label = NULL;

	if (of_property_read_string(camera7ldo->dev->of_node, "ldo-label",
				    &camera7ldo->label) &&
	    of_property_read_string(camera7ldo->dev->of_node, "ldo-type",
				    &camera7ldo->label)) {
		return;
	}
}

/*
 * The descriptor table is shared by all supported chips. The device tree
 * identifies each hardware rail with regulator-id, so child node order does
 * not affect the descriptor selected for a rail.
 */
static int camera7ldo_init_descs(struct camera7ldo *camera7ldo)
{
	struct device_node *regulators;
	struct device_node *child;
	const char *regulator_name;
	unsigned int count;
	unsigned int regulator_id;
	bool assigned[CAMERA7LDO_MAX_REGULATORS] = { false };

	memcpy(camera7ldo->descs, camera7ldo->chip->descs,
	       sizeof(camera7ldo->descs));

	regulators = of_get_child_by_name(camera7ldo->dev->of_node, "regulators");
	if (!regulators) {
		CAMERA7LDO_ERR(camera7ldo, "missing regulators node\n");
		return -EINVAL;
	}

	count = of_get_available_child_count(regulators);
	if (count != CAMERA7LDO_MAX_REGULATORS) {
		CAMERA7LDO_ERR(camera7ldo, "found %u regulators, expected %d\n", count,
			       CAMERA7LDO_MAX_REGULATORS);
		of_node_put(regulators);
		return -EINVAL;
	}

	for_each_available_child_of_node(regulators, child) {
		if (of_property_read_u32(child, "regulator-id", &regulator_id)) {
			CAMERA7LDO_ERR(camera7ldo,
				       "regulator child %pOF lacks regulator-id\n", child);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (regulator_id >= CAMERA7LDO_MAX_REGULATORS) {
			CAMERA7LDO_ERR(camera7ldo,
				       "regulator child %pOF has invalid regulator-id %u\n",
				       child, regulator_id);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (assigned[regulator_id]) {
			CAMERA7LDO_ERR(camera7ldo,
				       "duplicate regulator-id %u\n", regulator_id);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (of_property_read_string(child, "regulator-name", &regulator_name)) {
			CAMERA7LDO_ERR(camera7ldo,
				       "regulator child %pOF lacks regulator-name\n", child);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		camera7ldo->descs[regulator_id].name = regulator_name;
		camera7ldo->descs[regulator_id].of_match = child->name;
		assigned[regulator_id] = true;
	}

	of_node_put(regulators);

	return 0;
}

static int camera7ldo_i2c_probe(struct i2c_client *client,
				const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct regulator_config config = {};
	struct regulator_dev *rdev;
	struct camera7ldo *camera7ldo;
	int ret, i;

	camera7ldo = devm_kzalloc(dev, sizeof(struct camera7ldo), GFP_KERNEL);
	if (!camera7ldo) {
		return -ENOMEM;
	}

	camera7ldo->dev = dev;
	camera7ldo->client = client;
	i2c_set_clientdata(client, camera7ldo);

	/* the label has to exist before the first message */
	camera7ldo_set_label(camera7ldo);

	camera7ldo->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(camera7ldo->reset_gpio)) {
		ret = PTR_ERR(camera7ldo->reset_gpio);
		CAMERA7LDO_ERR(camera7ldo, "failed to request reset GPIO: %d\n", ret);
		return ret;
	}
	CAMERA7LDO_INFO(camera7ldo, "RESET GPIO number is %u\n",
			desc_to_gpio(camera7ldo->reset_gpio));

	camera7ldo_get_optional_vin(camera7ldo);

	camera7ldo_reset(camera7ldo);

	ret = camera7ldo_detect_chip(camera7ldo);
	if (ret) {
		return ret;
	}

	camera7ldo->regmap = devm_regmap_init_i2c(client, &camera7ldo_regmap_config);
	if (IS_ERR(camera7ldo->regmap)) {
		ret = PTR_ERR(camera7ldo->regmap);
		CAMERA7LDO_ERR(camera7ldo, "Failed to allocate register map: %d\n", ret);
		return ret;
	}

	config.dev = &client->dev;
	config.of_node = dev->of_node;
	config.regmap = camera7ldo->regmap;
	config.driver_data = camera7ldo;

	if (camera7ldo->chip->n_descs != ARRAY_SIZE(camera7ldo->descs) ||
	    camera7ldo->chip->n_descs != CAMERA7LDO_MAX_REGULATORS) {
		CAMERA7LDO_ERR(camera7ldo, "%s describes %zu rails, expected %d\n",
			       camera7ldo->chip->name, camera7ldo->chip->n_descs,
			       CAMERA7LDO_MAX_REGULATORS);
		return -EINVAL;
	}

	ret = camera7ldo_init_descs(camera7ldo);
	if (ret) {
		return ret;
	}

	/* Initialize the per-part registers. */
	for (i = 0; i < camera7ldo->chip->n_init_regs; i++) {
		ret = regmap_update_bits(camera7ldo->regmap,
					 camera7ldo->chip->init_regs[i].reg,
					 camera7ldo->chip->init_regs[i].mask,
					 camera7ldo->chip->init_regs[i].val);
		if (ret) {
			CAMERA7LDO_ERR(camera7ldo,
				       "failed to initialize reg 0x%02x mask 0x%02x to 0x%02x: %d\n",
				       camera7ldo->chip->init_regs[i].reg,
				       camera7ldo->chip->init_regs[i].mask,
				       camera7ldo->chip->init_regs[i].val, ret);
		}
		if (ret) {
			return ret;
		}
	}

	/* Instantiate the regulators */
	for (i = 0; i < CAMERA7LDO_MAX_REGULATORS; i++) {
		if (!camera7ldo->descs[i].name || camera7ldo->descs[i].id != i) {
			CAMERA7LDO_ERR(camera7ldo,
				       "invalid descriptor for regulator %d\n", i);
			return -EINVAL;
		}
		if (camera7ldo->descs[i].n_voltages > CAMERA7LDO_MAX_VSEL) {
			CAMERA7LDO_ERR(camera7ldo,
				       "%s has %u selectors, only %u fit the register\n",
				       camera7ldo->descs[i].name,
				       camera7ldo->descs[i].n_voltages,
				       CAMERA7LDO_MAX_VSEL);
			return -EINVAL;
		}

		rdev = devm_regulator_register(dev, &camera7ldo->descs[i], &config);
		if (IS_ERR(rdev)) {
			ret = PTR_ERR(rdev);
			CAMERA7LDO_ERR(camera7ldo,
				       "failed to register regulator %s (id %d): %d\n",
				       camera7ldo->descs[i].name, i, ret);
			return ret;
		}
	}

	register_debugfs(camera7ldo);

	return 0;
}

static void camera7ldo_i2c_remove(struct i2c_client *client)
{
	struct camera7ldo *camera7ldo = i2c_get_clientdata(client);

	unregister_debugfs(camera7ldo);
}

static void camera7ldo_shutdown(struct i2c_client *client)
{
	struct camera7ldo *camera7ldo = i2c_get_clientdata(client);
	int ret;

	if (system_state != SYSTEM_POWER_OFF) {
		return;
	}

	ret = regmap_write(camera7ldo->regmap, CAMERA7LDO_LDO_EN, CAMERA7LDO_SYS_EN);
	if (ret) {
		/* i2c_driver.shutdown() is void; report the failure through the log. */
		CAMERA7LDO_ERR(camera7ldo, "failed to disable LDOs: %d\n", ret);
		return;
	}
}

static int __maybe_unused camera7ldo_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct camera7ldo *camera7ldo = i2c_get_clientdata(client);
	int ret, i;

	ret = regmap_read(camera7ldo->regmap, CAMERA7LDO_LDO_EN, &camera7ldo->ldo_en);
	if (ret) {
		CAMERA7LDO_ERR(camera7ldo, "failed to save LDO_EN: %d\n", ret);
		return ret;
	}

	for (i = 0; i < CAMERA7LDO_MAX_REGULATORS; i++) {
		ret = regmap_read(camera7ldo->regmap, CAMERA7LDO_LDO1_VOUT + i,
				  &camera7ldo->ldo_vout[i]);
		if (ret) {
			CAMERA7LDO_ERR(camera7ldo, "failed to save LDO%d VOUT: %d\n",
				       i + 1, ret);
			return ret;
		}
	}

	return 0;
}

static int __maybe_unused camera7ldo_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct camera7ldo *camera7ldo = i2c_get_clientdata(client);
	int ret, i;

	for (i = 0; i < CAMERA7LDO_MAX_REGULATORS; i++) {
		ret = regmap_write(camera7ldo->regmap, CAMERA7LDO_LDO1_VOUT + i,
				   camera7ldo->ldo_vout[i]);
		if (ret) {
			CAMERA7LDO_ERR(camera7ldo, "failed to restore LDO%d VOUT: %d\n",
				       i + 1, ret);
			return ret;
		}
	}

	ret = regmap_write(camera7ldo->regmap, CAMERA7LDO_LDO_EN, camera7ldo->ldo_en);
	if (ret) {
		CAMERA7LDO_ERR(camera7ldo, "failed to restore LDO_EN: %d\n", ret);
		return ret;
	}

	return 0;
}

static SIMPLE_DEV_PM_OPS(camera7ldo_pm_ops,
			 camera7ldo_suspend, camera7ldo_resume);

static const struct i2c_device_id camera7ldo_i2c_id[] = {
	{ "camera7ldo", 0 },
	{ }
};

MODULE_DEVICE_TABLE(i2c, camera7ldo_i2c_id);

static const struct of_device_id camera7ldo_of_match[] = {
	{ .compatible = "nothing,camera7ldo" },
	{}
};
MODULE_DEVICE_TABLE(of, camera7ldo_of_match);

static struct i2c_driver camera7ldo_i2c_driver = {
	.driver = {
		.name = "camera7ldo",
		.of_match_table = of_match_ptr(camera7ldo_of_match),
		.pm = &camera7ldo_pm_ops,
	},
	.id_table = camera7ldo_i2c_id,
	.probe	= camera7ldo_i2c_probe,
	.remove	= camera7ldo_i2c_remove,
	.shutdown = camera7ldo_shutdown,
};

module_i2c_driver(camera7ldo_i2c_driver);

MODULE_DESCRIPTION("Camera seven channel LDO "
		   "(SGM38120/ET5917) regulator driver");
MODULE_LICENSE("GPL");
