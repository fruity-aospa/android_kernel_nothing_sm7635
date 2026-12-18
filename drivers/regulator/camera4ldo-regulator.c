/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Willsemi Co. Ltd.
 *
 * Regulator driver for the four channel camera LDO PMIC used on this board.
 * Two parts are supported today, the AW37004 and the WR1241, and more can be
 * added as table entries in camera4ldo_chips[] without touching the code.
 *
 * WHICH PART IS FITTED IS DECIDED BY THE CHIP ID, NEVER BY THE DEVICE TREE.
 * CHIP_ID2 at 0x19 is read at probe time and looked up in camera4ldo_chips[],
 * which carries the output voltage grid
 * and the current limit tables of each part, the same way
 * camera7ldo-regulator.c does it.
 *
 * A caveat that is worth spelling out, because it is not a driver limitation
 * but a property of these two parts: the AW37004 and the WR1241 are register
 * compatible down to the reported id, so the lookup cannot separate them.
 *
 *	- same register map (CHIP_ID 0x00, CLMTCR 0x01, DISCR 0x02, the four
 *	  VOUT registers 0x03..0x06, the sequencer pair 0x0A/0x0B, ENCR 0x0E,
 *	  SEQCR 0x0F and CHIP_ID2 0x19),
 *	- same output voltage formulas (DVDDx = 0.6V + d * 6mV,
 *	  AVDDx = 1.2V + d * 12.5mV),
 *	- same current limit grid (ILIMIT_TYP + 0 / 140 / 280 / 420mA),
 *	- same 7 bit I2C slave address 0x28,
 *	- and both report CHIP_ID2 = 0x04.
 *
 * They therefore share one camera4ldo_chips[] entry, named after both. Since
 * they are electrically interchangeable this costs nothing; a third part that
 * reports a different id gets its own entry, its own name and its own grid.
 *
 * Several of these chips can be fitted at once. The device tree can label each
 * one through the optional "ldo-label" property (or the older "ldo-type"), and
 * that label is printed in front of every message this driver emits, so two
 * identical parts can be told apart in the log.
 *
 * The four rails are named LDO1..LDO4 here and DVDD1, DVDD2, AVDD1, AVDD2 in
 * the datasheets, in that order.
 */

#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>
#include <linux/string.h>

#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

#define CAMERA4LDO_CHIP_ID          0x00

#define CAMERA4LDO_CLMTCR           0x01
#define CAMERA4LDO_DISCR            0x02
#define CAMERA4LDO_LDO1_VOUT        0x03
#define CAMERA4LDO_LDO2_VOUT        0x04
#define CAMERA4LDO_LDO3_VOUT        0x05
#define CAMERA4LDO_LDO4_VOUT        0x06

#define CAMERA4LDO_LDO1_LDO2_SEQ    0x0A
#define CAMERA4LDO_LDO3_LDO4_SEQ    0x0B
#define CAMERA4LDO_LDO_EN            0x0E
#define CAMERA4LDO_SEQCR            0x0F

#define CAMERA4LDO_CHIP_ID2         0x19
#define CAMERA4LDO_MAX_REG_NO		CAMERA4LDO_CHIP_ID2
#define CAMERA4LDO_VSEL_MASK		0xFF
/* the VOUT registers are 8 bit wide, so at most 256 selectors exist */
#define CAMERA4LDO_MAX_VSEL		    256

#define DEBUG_NAME		"camera4ldo"
#define DEBUG_MAX_REG_NO	CAMERA4LDO_MAX_REG_NO

enum camera4ldo_regulators {
	CAMERA4LDO_REGULATOR_LDO1 = 0,
	CAMERA4LDO_REGULATOR_LDO2,
	CAMERA4LDO_REGULATOR_LDO3,
	CAMERA4LDO_REGULATOR_LDO4,
	CAMERA4LDO_MAX_REGULATORS,
};

struct reg_value {
	unsigned int reg;
	unsigned int val;
	unsigned int mask;
};

/*
 * Everything that differs between the supported parts. Adding a third one is a
 * new entry here plus its regulator_desc tables, no code change.
 */
struct camera4ldo_chip {
	const char *name;
	/*
	 * The i2c address this part answers on. camera4ldo_detect_chip() writes
	 * it into the i2c client before reading the ids, so the address the part
	 * is talked to on comes from here and not from the device tree.
	 */
	unsigned short i2c_addr;
	/* registers holding the ids, and the values they report under the masks */
	unsigned int chip_id_reg;
	unsigned int chip_id_expect;
	unsigned int chip_id_mask;
	/* per part output voltage grid, CAMERA4LDO_MAX_REGULATORS entries */
	const struct regulator_desc *descs;
	size_t n_descs;
	/* per part registers initialized at probe time */
	const struct reg_value *init_regs;
	size_t n_init_regs;
};

struct camera4ldo {
	struct device *dev;
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *en_gpio;
	const struct camera4ldo_chip *chip;
	/* Per-instance copies with device-tree-specific regulator match names. */
	struct regulator_desc descs[CAMERA4LDO_MAX_REGULATORS];
	/* Optional per-rail input supplies from vin1-supply through vin4-supply. */
	struct regulator *vin[CAMERA4LDO_MAX_REGULATORS];
	/* Instance label from the device tree, or NULL when none is supplied. */
	const char *label;
	unsigned int ldo_vout[CAMERA4LDO_MAX_REGULATORS];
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

#define CAMERA4LDO_DBG_LOG	0x1

/*
 * All logging goes through these so that the instance label is never forgotten.
 * The raw label is used directly and is empty when the device tree gives none.
 */
#define CAMERA4LDO_INFO(c4l, fmt, ...)					\
	dev_info((c4l)->dev, "%s" fmt, (c4l)->label ?: "", ##__VA_ARGS__)

#define CAMERA4LDO_WARN(c4l, fmt, ...)					\
	dev_warn((c4l)->dev, "%s" fmt, (c4l)->label ?: "", ##__VA_ARGS__)

#define CAMERA4LDO_ERR(c4l, fmt, ...)					\
	dev_err((c4l)->dev, "%s" fmt, (c4l)->label ?: "", ##__VA_ARGS__)

#define CAMERA4LDO_DBG(c4l, fmt, ...)					\
	do {								\
		if (debug_en & CAMERA4LDO_DBG_LOG) {			\
			CAMERA4LDO_INFO(c4l, fmt, ##__VA_ARGS__);	\
		}							\
	} while (0)

/* Use the descriptor name to avoid a dependency on a non-exported helper. */
#define CAMERA4LDO_RDEV_DBG(rdev, fmt, ...)				\
	do {								\
		if (debug_en & CAMERA4LDO_DBG_LOG) {			\
			dev_info((rdev)->dev.parent, "%s[%s]" fmt,	\
				 camera4ldo_rdev_label(rdev) ?: "",	\
				 (rdev)->desc->name, ##__VA_ARGS__);	\
		}							\
	} while (0)

#define CAMERA4LDO_RDEV_ERR(rdev, fmt, ...)				\
	dev_err((rdev)->dev.parent, "%s[%s]" fmt,			\
		camera4ldo_rdev_label(rdev) ?: "",		\
		(rdev)->desc->name, ##__VA_ARGS__)

static int camera4ldo_sel_to_uv(const struct regulator_desc *desc, unsigned int sel)
{
	return desc->min_uV + desc->uV_step * (sel - desc->linear_min_sel);
}

static int camera4ldo_regulator_set_voltage(struct regulator_dev *rdev, int min_uV,
					     int max_uV, unsigned int *selector);
static int camera4ldo_regulator_enable(struct regulator_dev *rdev);
static int camera4ldo_regulator_disable(struct regulator_dev *rdev);

static const struct regulator_ops camera4ldo_reg_ops = {
	.list_voltage		= regulator_list_voltage_linear,
	.map_voltage		= regulator_map_voltage_linear,
	.get_voltage_sel	= regulator_get_voltage_sel_regmap,
	.set_voltage		= camera4ldo_regulator_set_voltage,
	.set_current_limit	= regulator_set_current_limit_regmap,
	.get_current_limit	= regulator_get_current_limit_regmap,
	.enable			= camera4ldo_regulator_enable,
	.disable		= camera4ldo_regulator_disable,
	.is_enabled		= regulator_is_enabled_regmap,
};

#define CAMERA4LDO_DESC(_id, _match, _min, _max, _step, _vreg, _vmask,		\
	 _ereg, _emask, _enval, _disval, _curr_table, _creg, _cmask, _minsel)	\
	{									\
		.id		= (_id),					\
		.name		= (_match),					\
		.of_match	= of_match_ptr(_match),				\
		.min_uV		= (_min),					\
		.uV_step	= (_step),					\
		.n_voltages	= (((_max) - (_min)) / (_step) + 1 + _minsel),	\
		.n_current_limits = ARRAY_SIZE(_curr_table),			\
		.regulators_node = of_match_ptr("regulators"),			\
		.type		= REGULATOR_VOLTAGE,				\
		.vsel_reg	= (_vreg),					\
		.vsel_mask	= (_vmask),					\
		.csel_reg	= (_creg),					\
		.csel_mask	= (_cmask),					\
		.enable_reg	= (_ereg),					\
		.enable_mask	= (_emask),					\
		.enable_val	= (_enval),					\
		.disable_val	= (_disval),					\
		.ops		= &camera4ldo_reg_ops,				\
		.curr_table	= _curr_table,					\
		.linear_min_sel	= _minsel,					\
		.owner		= THIS_MODULE,					\
	}

#define AW37004_WR1241_I2C_ADDR        0x28
#define AW37004_WR1241_CHIP_ID_REG     CAMERA4LDO_CHIP_ID2
#define AW37004_WR1241_CHIP_ID_EXP     0x04
#define AW37004_WR1241_CHIP_ID_MASK    0xFF



static const unsigned int aw37004_wr1241_crtable_dvdd[] = {
	1300000, 1440000, 1580000, 1720000,
};
static const unsigned int aw37004_wr1241_crtable_avdd[] = {
	480000, 620000, 760000, 900000,
};
/*
 * AW37004 / WR1241, REG0x03..REG0x06:
 *	LDO1/LDO2 (DVDD1/DVDD2) = 0.6V + d * 6mV,    d = 0x00..0xFF -> 600..2130mV
 *	LDO3/LDO4 (AVDD1/AVDD2) = 1.2V + d * 12.5mV, d = 0x00..0xFF -> 1200..4387.5mV
 */
static const struct regulator_desc aw37004_wr1241_reg[] = {
	CAMERA4LDO_DESC(CAMERA4LDO_REGULATOR_LDO1, "CAM4LDO_LDO1", 600000, 2130000, 6000,
		     CAMERA4LDO_LDO1_VOUT, CAMERA4LDO_VSEL_MASK, CAMERA4LDO_LDO_EN, BIT(0),
			 BIT(0), 0, aw37004_wr1241_crtable_dvdd, CAMERA4LDO_CLMTCR, GENMASK(1, 0), 0),
	CAMERA4LDO_DESC(CAMERA4LDO_REGULATOR_LDO2, "CAM4LDO_LDO2", 600000, 2130000, 6000,
		     CAMERA4LDO_LDO2_VOUT, CAMERA4LDO_VSEL_MASK, CAMERA4LDO_LDO_EN, BIT(1),
			 BIT(1), 0, aw37004_wr1241_crtable_dvdd, CAMERA4LDO_CLMTCR, GENMASK(3, 2), 0),
	CAMERA4LDO_DESC(CAMERA4LDO_REGULATOR_LDO3, "CAM4LDO_LDO3", 1200000, 4387500, 12500,
		     CAMERA4LDO_LDO3_VOUT, CAMERA4LDO_VSEL_MASK, CAMERA4LDO_LDO_EN, BIT(2),
			 BIT(2), 0, aw37004_wr1241_crtable_avdd, CAMERA4LDO_CLMTCR, GENMASK(5, 4), 0),
	CAMERA4LDO_DESC(CAMERA4LDO_REGULATOR_LDO4, "CAM4LDO_LDO4", 1200000, 4387500, 12500,
		     CAMERA4LDO_LDO4_VOUT, CAMERA4LDO_VSEL_MASK, CAMERA4LDO_LDO_EN, BIT(3),
			 BIT(3), 0, aw37004_wr1241_crtable_avdd, CAMERA4LDO_CLMTCR, GENMASK(7, 6), 0),
};
static const struct reg_value aw37004_wr1241_init_regs[] = {
	{ CAMERA4LDO_LDO1_VOUT,	0x00, CAMERA4LDO_VSEL_MASK },
	{ CAMERA4LDO_LDO2_VOUT,	0x00, CAMERA4LDO_VSEL_MASK },
	{ CAMERA4LDO_LDO3_VOUT,	0x00, CAMERA4LDO_VSEL_MASK },
	{ CAMERA4LDO_LDO4_VOUT,	0x00, CAMERA4LDO_VSEL_MASK },
	{ CAMERA4LDO_LDO_EN,	0x00, GENMASK(3, 0) },
};

static const struct camera4ldo_chip camera4ldo_chips[] = {
	{ /* CAMERA4LDO_CHIP_AW37004_WR1241 */
		.name		= "aw37004/wr1241",
		.i2c_addr	= AW37004_WR1241_I2C_ADDR,
		.chip_id_reg	= AW37004_WR1241_CHIP_ID_REG,
		.chip_id_expect	= AW37004_WR1241_CHIP_ID_EXP,
		.chip_id_mask	= AW37004_WR1241_CHIP_ID_MASK,
		.descs		= aw37004_wr1241_reg,
		.n_descs	= ARRAY_SIZE(aw37004_wr1241_reg),
		.init_regs	= aw37004_wr1241_init_regs,
		.n_init_regs	= ARRAY_SIZE(aw37004_wr1241_init_regs),
	}
};

/*
 * The regulator ops only get a regulator_dev, so the label is fetched back out
 * of the driver data the regulator_config carried at registration time.
 */
static inline const char *camera4ldo_rdev_label(struct regulator_dev *rdev)
{
	struct camera4ldo *camera4ldo = rdev_get_drvdata(rdev);

	return camera4ldo ? camera4ldo->label : NULL;
}

/*
 * Align a requested voltage window to the step grid and return the selector to
 * program.
 *
 * A grid point inside [min_uV, max_uV] wins when one exists. Otherwise the
 * alignment is downwards, so the programmed voltage sits below the requested
 * window rather than above it - a [2800000, 2800000]uV request on the
 * 1.2V + d * 12.5mV grid has no grid point to hit and becomes 2793750uV. This
 * is deliberate: overvolting a camera rail is worse than undervolting it, and
 * consumers that need the window honoured have to read the voltage back.
 *
 * Starting from the floor of min_uV, the only candidate that can still land
 * inside the window is the next selector up, so a single step is enough.
 *
 * The two ends are clamped to what the part can do, so a request below the
 * grid comes back as linear_min_sel and one above it as the last selector.
 */
static unsigned int camera4ldo_uv_to_sel(const struct regulator_desc *desc,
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
	if (camera4ldo_sel_to_uv(desc, sel) < min_uV &&
	    camera4ldo_sel_to_uv(desc, sel + 1) <= max_uV) {
		sel++;
	}

	return sel;
}

/* Compute the step-aligned selector first, then program it. */
static int camera4ldo_regulator_set_voltage(struct regulator_dev *rdev, int min_uV,
					    int max_uV, unsigned int *selector)
{
	const struct regulator_desc *desc = rdev->desc;
	int hw_min = camera4ldo_sel_to_uv(desc, desc->linear_min_sel);
	int hw_max = camera4ldo_sel_to_uv(desc, desc->n_voltages - 1);
	unsigned int sel;
	int uV, ret;

	sel = camera4ldo_uv_to_sel(desc, min_uV, max_uV);
	uV = camera4ldo_sel_to_uv(desc, sel);

	if (min_uV > hw_max || max_uV < hw_min) {
		CAMERA4LDO_RDEV_ERR(rdev,
				    "request [%d, %d]uV out of range [%d, %d]uV, clamped to %duV\n",
				    min_uV, max_uV, hw_min, hw_max, uV);
	}
	CAMERA4LDO_RDEV_DBG(rdev,
			    "set voltage request [%d, %d]uV, aligned %duV (sel 0x%02x)\n",
			    min_uV, max_uV, uV, sel);

	ret = regulator_set_voltage_sel_regmap(rdev, sel);
	if (ret) {
		CAMERA4LDO_RDEV_ERR(rdev, "failed to write vsel 0x%02x: %d\n", sel, ret);
		return ret;
	}

	*selector = sel;

	return 0;
}

static int camera4ldo_regulator_enable(struct regulator_dev *rdev)
{
	struct camera4ldo *camera4ldo = rdev_get_drvdata(rdev);
	struct regulator *vin = camera4ldo->vin[rdev->desc->id];
	int ret;

	CAMERA4LDO_RDEV_DBG(rdev, "enable regulator %s, VIN %s\n",
			    rdev->desc->name, vin ? "configured" : "not configured");

	if (vin) {
		ret = regulator_enable(vin);
		if (ret) {
			return ret;
		}
	}

	ret = regulator_enable_regmap(rdev);
	CAMERA4LDO_RDEV_DBG(rdev, "enable regulator %s result %d\n",
			    rdev->desc->name, ret);
	if (ret && vin) {
		regulator_disable(vin);
	}

	return ret;
}

static int camera4ldo_regulator_disable(struct regulator_dev *rdev)
{
	struct camera4ldo *camera4ldo = rdev_get_drvdata(rdev);
	struct regulator *vin = camera4ldo->vin[rdev->desc->id];
	int ret;

	CAMERA4LDO_RDEV_DBG(rdev, "disable regulator %s, VIN %s\n",
			    rdev->desc->name, vin ? "configured" : "not configured");

	ret = regulator_disable_regmap(rdev);
	if (!ret && vin) {
		regulator_disable(vin);
	}

	return ret;
}

static void camera4ldo_get_optional_vin(struct camera4ldo *camera4ldo)
{
	static const char * const vin_names[] = {
		"vin1", "vin2", "vin3", "vin4" };
	struct regulator *vin;
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(vin_names); i++) {
		vin = devm_regulator_get_optional(camera4ldo->dev, vin_names[i]);
		if (IS_ERR(vin)) {
			ret = PTR_ERR(vin);
			CAMERA4LDO_INFO(camera4ldo,
				       "not get optional %s-supply: %d\n",
				       vin_names[i], ret);
			continue;
		}

		camera4ldo->vin[i] = vin;
	}
}

static const struct regmap_config camera4ldo_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = CAMERA4LDO_MAX_REG_NO,
	.cache_type = REGCACHE_NONE,
};

/*
 * Every instance gets its own directory, so several fitted chips are all
 * reachable:
 *
 *	debugfs/camera4ldo/reg		a chip with no label in the device tree
 *	debugfs/camera4ldo<label>/reg	one directory per labeled chip
 *
 * <label> is the "ldo-label" (or "ldo-type") string appended verbatim, so the
 * device tree decides the separator: ldo-label = "_UW" gives
 * debugfs/camera4ldo_UW/reg. There is no shared state between instances, each one
 * creates and removes its own directory.
 */

static int debug_reg_show(struct seq_file *m, void *v)
{
	struct camera4ldo *camera4ldo = m->private;
	unsigned int reg, val;
	int ret;

	if (!camera4ldo) {
		return -EINVAL;
	}

	/* the label says which of several fitted parts this node talks to */
	seq_printf(m, "chip: %s%s (i2c 0x%02x)\n", camera4ldo->label ?: "",
		   camera4ldo->chip->name, camera4ldo->client->addr);

	if (camera4ldo->debug_reg_valid) {
		reg = camera4ldo->debug_reg;

		ret = regmap_read(camera4ldo->regmap, reg, &val);
		if (ret) {
			seq_printf(m, "0x%02x: read failed (%d)\n", reg, ret);
		} else {
			seq_printf(m, "0x%02x: 0x%02x\n", reg, val);
		}

		return 0;
	}

	/* no register selected yet, dump all of them */
	for (reg = 0; reg <= DEBUG_MAX_REG_NO; reg++) {
		ret = regmap_read(camera4ldo->regmap, reg, &val);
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
	struct camera4ldo *camera4ldo = file_inode(file)->i_private;
	unsigned int reg, val;
	char kbuf[32];
	int ret;

	if (!camera4ldo) {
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
		CAMERA4LDO_WARN(camera4ldo, "sscanf failed (%d)\n", ret);
		return -EINVAL;
	}

	if (reg > DEBUG_MAX_REG_NO) {
		CAMERA4LDO_WARN(camera4ldo, "reg 0x%x is out of range\n", reg);
		return -EINVAL;
	}

	if (ret == 1) {
		ret = regmap_read(camera4ldo->regmap, reg, &val);
		if (ret) {
			CAMERA4LDO_WARN(camera4ldo, "[%s]read 0x%02x failed (%d)\n",
					camera4ldo->chip->name, reg, ret);
			return ret;
		}
		CAMERA4LDO_INFO(camera4ldo, "[%s]read 0x%02x: 0x%02x\n",
				camera4ldo->chip->name, reg, val);
	} else {
		if (val > 0xff) {
			CAMERA4LDO_WARN(camera4ldo, "val 0x%x is out of range\n", val);
			return -EINVAL;
		}
		ret = regmap_write(camera4ldo->regmap, reg, val);
		if (ret) {
			CAMERA4LDO_WARN(camera4ldo, "[%s]write 0x%02x failed (%d)\n",
					camera4ldo->chip->name, reg, ret);
			return ret;
		}
		CAMERA4LDO_INFO(camera4ldo, "[%s]write 0x%02x: 0x%02x\n",
				camera4ldo->chip->name, reg, val);
	}

	camera4ldo->debug_reg = reg;
	camera4ldo->debug_reg_valid = true;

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

static void register_debugfs(struct camera4ldo *camera4ldo)
{
	const char *name = DEBUG_NAME;

	if (camera4ldo->label) {
		name = devm_kasprintf(camera4ldo->dev, GFP_KERNEL, "%s%s",
				      DEBUG_NAME, camera4ldo->label);
		if (!name) {
			return;
		}
	}

	camera4ldo->debug_dir = debugfs_create_dir(name, NULL);
	if (IS_ERR_OR_NULL(camera4ldo->debug_dir)) {
		camera4ldo->debug_dir = NULL;
		CAMERA4LDO_WARN(camera4ldo, "failed to create debugfs/%s\n", name);
		return;
	}

	if (IS_ERR_OR_NULL(debugfs_create_file("reg", 0644,
					 camera4ldo->debug_dir, camera4ldo,
					 &debug_reg_fops))) {
		CAMERA4LDO_WARN(camera4ldo, "failed to create debugfs/%s/reg\n", name);
		debugfs_remove_recursive(camera4ldo->debug_dir);
		camera4ldo->debug_dir = NULL;
		return;
	}

	CAMERA4LDO_INFO(camera4ldo, "debug node debugfs/%s/reg\n", name);
}

static void unregister_debugfs(struct camera4ldo *camera4ldo)
{
	if (!camera4ldo->debug_dir) {
		return;
	}

	debugfs_remove_recursive(camera4ldo->debug_dir);
	camera4ldo->debug_dir = NULL;
}

static void camera4ldo_enable(struct camera4ldo *camera4ldo)
{
	if (camera4ldo->en_gpio) {
		gpiod_set_value_cansleep(camera4ldo->en_gpio, 0);
	}
	usleep_range(1000, 1100);
}

static bool camera4ldo_chip_id_matches(const struct camera4ldo_chip *chip, int id)
{
	return id >= 0 &&
	       ((unsigned int)id & chip->chip_id_mask) == chip->chip_id_expect;
}

static int camera4ldo_detect_chip(struct camera4ldo *camera4ldo)
{
	struct i2c_client *client = camera4ldo->client;
	const unsigned short dt_addr = client->addr;
	const struct camera4ldo_chip *chip;
	int id;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(camera4ldo_chips); i++) {
		chip = &camera4ldo_chips[i];

		/* talk to this candidate on the address it answers on */
		client->addr = chip->i2c_addr;

		id = i2c_smbus_read_byte_data(client, chip->chip_id_reg);
		if (id < 0) {
			CAMERA4LDO_DBG(camera4ldo,
				       "%s: id reg 0x%02x unreadable on 0x%x (%d)\n",
				       chip->name, chip->chip_id_reg, client->addr, id);
			continue;
		}

		if (camera4ldo_chip_id_matches(chip, id)) {
			/* the client keeps this address for the rest of its life */
			camera4ldo->chip = chip;
			CAMERA4LDO_INFO(camera4ldo,
					"%s probe, chip id 0x%02x on i2c 0x%x\n",
					chip->name, id, client->addr);
			if (client->addr != dt_addr) {
				CAMERA4LDO_INFO(camera4ldo,
						"i2c addr 0x%x comes from the chip table, device tree says 0x%x\n",
						client->addr, dt_addr);
			}
			return 0;
		}

		CAMERA4LDO_DBG(camera4ldo,
			       "%s: read ID 0x%02x, expected 0x%02x/0x%02x\n",
			       chip->name, id, chip->chip_id_expect, chip->chip_id_mask);
	}

	client->addr = dt_addr;
	CAMERA4LDO_ERR(camera4ldo, "no supported chip detected\n");
	return -ENODEV;
}

static int camera4ldo_get_en_gpio(struct camera4ldo *camera4ldo)
{
	struct device *dev = camera4ldo->dev;

	camera4ldo->en_gpio = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(camera4ldo->en_gpio)) {
		return PTR_ERR(camera4ldo->en_gpio);
	}

	if (!camera4ldo->en_gpio) {
		camera4ldo->en_gpio = devm_gpiod_get_optional(dev, "reset",
							     GPIOD_OUT_LOW);
		if (IS_ERR(camera4ldo->en_gpio)) {
			return PTR_ERR(camera4ldo->en_gpio);
		}
	}

	if (camera4ldo->en_gpio) {
		CAMERA4LDO_INFO(camera4ldo, "EN GPIO number is %u\n",
				desc_to_gpio(camera4ldo->en_gpio));
	} else {
		CAMERA4LDO_INFO(camera4ldo, "no EN GPIO, assuming it is tied low\n");
	}

	return 0;
}

static void camera4ldo_set_label(struct camera4ldo *camera4ldo)
{
	camera4ldo->label = NULL;

	if (of_property_read_string(camera4ldo->dev->of_node, "ldo-label",
				    &camera4ldo->label) &&
	    of_property_read_string(camera4ldo->dev->of_node, "ldo-type",
				    &camera4ldo->label)) {
		return;
	}
}

/*
 * The descriptor table is shared by all supported chips. The device tree
 * identifies each hardware rail with regulator-id, so child node order does
 * not affect the descriptor selected for a rail.
 */
static int camera4ldo_init_descs(struct camera4ldo *camera4ldo)
{
	struct device_node *regulators;
	struct device_node *child;
	const char *regulator_name;
	unsigned int count;
	unsigned int regulator_id;
	bool assigned[CAMERA4LDO_MAX_REGULATORS] = { false };

	memcpy(camera4ldo->descs, camera4ldo->chip->descs,
	       sizeof(camera4ldo->descs));

	regulators = of_get_child_by_name(camera4ldo->dev->of_node, "regulators");
	if (!regulators) {
		CAMERA4LDO_ERR(camera4ldo, "missing regulators node\n");
		return -EINVAL;
	}

	count = of_get_available_child_count(regulators);
	if (count != CAMERA4LDO_MAX_REGULATORS) {
		CAMERA4LDO_ERR(camera4ldo, "found %u regulators, expected %d\n", count,
			       CAMERA4LDO_MAX_REGULATORS);
		of_node_put(regulators);
		return -EINVAL;
	}

	for_each_available_child_of_node(regulators, child) {
		if (of_property_read_u32(child, "regulator-id", &regulator_id)) {
			CAMERA4LDO_ERR(camera4ldo,
				       "regulator child %pOF lacks regulator-id\n", child);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (regulator_id >= CAMERA4LDO_MAX_REGULATORS) {
			CAMERA4LDO_ERR(camera4ldo,
				       "regulator child %pOF has invalid regulator-id %u\n",
				       child, regulator_id);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (assigned[regulator_id]) {
			CAMERA4LDO_ERR(camera4ldo,
				       "duplicate regulator-id %u\n", regulator_id);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		if (of_property_read_string(child, "regulator-name", &regulator_name)) {
			CAMERA4LDO_ERR(camera4ldo,
				       "regulator child %pOF lacks regulator-name\n", child);
			of_node_put(child);
			of_node_put(regulators);
			return -EINVAL;
		}

		camera4ldo->descs[regulator_id].name = regulator_name;
		camera4ldo->descs[regulator_id].of_match = child->name;
		assigned[regulator_id] = true;
	}

	of_node_put(regulators);

	return 0;
}

static int camera4ldo_i2c_probe(struct i2c_client *client,
				const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct regulator_config config = {};
	struct regulator_dev *rdev;
	struct camera4ldo *camera4ldo;
	int ret, i;

	camera4ldo = devm_kzalloc(dev, sizeof(*camera4ldo), GFP_KERNEL);
	if (!camera4ldo) {
		return -ENOMEM;
	}

	camera4ldo->dev = dev;
	camera4ldo->client = client;
	i2c_set_clientdata(client, camera4ldo);

	/* the label has to exist before the first message */
	camera4ldo_set_label(camera4ldo);

	ret = camera4ldo_get_en_gpio(camera4ldo);
	if (ret) {
		CAMERA4LDO_ERR(camera4ldo, "failed to request EN GPIO: %d\n", ret);
		return ret;
	}

	camera4ldo_get_optional_vin(camera4ldo);

	camera4ldo_enable(camera4ldo);  /* enable */

	/* sets camera4ldo->chip and the address the client talks on */
	ret = camera4ldo_detect_chip(camera4ldo);
	if (ret) {
		return ret;
	}

	camera4ldo->regmap = devm_regmap_init_i2c(client, &camera4ldo_regmap_config);
	if (IS_ERR(camera4ldo->regmap)) {
		ret = PTR_ERR(camera4ldo->regmap);
		CAMERA4LDO_ERR(camera4ldo, "Failed to allocate register map: %d\n", ret);
		return ret;
	}

	config.dev = &client->dev;
	config.of_node = dev->of_node;
	config.regmap = camera4ldo->regmap;
	config.driver_data = camera4ldo;

	if (camera4ldo->chip->n_descs != ARRAY_SIZE(camera4ldo->descs) ||
	    camera4ldo->chip->n_descs != CAMERA4LDO_MAX_REGULATORS) {
		CAMERA4LDO_ERR(camera4ldo, "%s describes %zu rails, expected %d\n",
			       camera4ldo->chip->name, camera4ldo->chip->n_descs,
			       CAMERA4LDO_MAX_REGULATORS);
		return -EINVAL;
	}

	ret = camera4ldo_init_descs(camera4ldo);
	if (ret) {
		return ret;
	}

	/* Initialize the per-part registers. */
	for (i = 0; i < camera4ldo->chip->n_init_regs; i++) {
		ret = regmap_update_bits(camera4ldo->regmap,
					 camera4ldo->chip->init_regs[i].reg,
					 camera4ldo->chip->init_regs[i].mask,
					 camera4ldo->chip->init_regs[i].val);
		if (ret) {
			CAMERA4LDO_ERR(camera4ldo,
				       "failed to initialize reg 0x%02x mask 0x%02x to 0x%02x: %d\n",
				       camera4ldo->chip->init_regs[i].reg,
				       camera4ldo->chip->init_regs[i].mask,
				       camera4ldo->chip->init_regs[i].val, ret);
		}
		if (ret) {
			return ret;
		}
	}

	/* Instantiate the regulators */
	for (i = 0; i < CAMERA4LDO_MAX_REGULATORS; i++) {
		if (!camera4ldo->descs[i].name || camera4ldo->descs[i].id != i) {
			CAMERA4LDO_ERR(camera4ldo,
				       "invalid descriptor for regulator %d\n", i);
			return -EINVAL;
		}
		if (camera4ldo->descs[i].n_voltages > CAMERA4LDO_MAX_VSEL) {
			CAMERA4LDO_ERR(camera4ldo,
				       "%s has %u selectors, only %u fit the register\n",
				       camera4ldo->descs[i].name,
				       camera4ldo->descs[i].n_voltages,
				       CAMERA4LDO_MAX_VSEL);
			return -EINVAL;
		}

		rdev = devm_regulator_register(dev, &camera4ldo->descs[i], &config);
		if (IS_ERR(rdev)) {
			ret = PTR_ERR(rdev);
			CAMERA4LDO_ERR(camera4ldo,
				       "failed to register regulator %s (id %d): %d\n",
				       camera4ldo->descs[i].name, i, ret);
			return ret;
		}
	}

	register_debugfs(camera4ldo);

	return 0;
}

static void camera4ldo_i2c_remove(struct i2c_client *client)
{
	struct camera4ldo *camera4ldo = i2c_get_clientdata(client);

	unregister_debugfs(camera4ldo);
}

static void camera4ldo_shutdown(struct i2c_client *client)
{
	struct camera4ldo *camera4ldo = i2c_get_clientdata(client);
	int ret;

	if (system_state != SYSTEM_POWER_OFF) {
		return;
	}

	ret = regmap_write(camera4ldo->regmap, CAMERA4LDO_LDO_EN, 0);
	if (ret) {
		CAMERA4LDO_ERR(camera4ldo, "failed to disable LDOs: %d\n", ret);
	}
}

static int __maybe_unused camera4ldo_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct camera4ldo *camera4ldo = i2c_get_clientdata(client);
	int ret, i;

	ret = regmap_read(camera4ldo->regmap, CAMERA4LDO_LDO_EN, &camera4ldo->ldo_en);
	if (ret) {
		CAMERA4LDO_ERR(camera4ldo, "failed to save ENCR: %d\n", ret);
		return ret;
	}

	for (i = 0; i < CAMERA4LDO_MAX_REGULATORS; i++) {
		ret = regmap_read(camera4ldo->regmap, CAMERA4LDO_LDO1_VOUT + i,
				  &camera4ldo->ldo_vout[i]);
		if (ret) {
			CAMERA4LDO_ERR(camera4ldo, "failed to save LDO%d VOUT: %d\n",
				       i + 1, ret);
			return ret;
		}
	}

	return 0;
}

static int __maybe_unused camera4ldo_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct camera4ldo *camera4ldo = i2c_get_clientdata(client);
	int ret, i;

	for (i = 0; i < CAMERA4LDO_MAX_REGULATORS; i++) {
		ret = regmap_write(camera4ldo->regmap, CAMERA4LDO_LDO1_VOUT + i,
				   camera4ldo->ldo_vout[i]);
		if (ret) {
			CAMERA4LDO_ERR(camera4ldo, "failed to restore LDO%d VOUT: %d\n",
				       i + 1, ret);
			return ret;
		}
	}

	ret = regmap_write(camera4ldo->regmap, CAMERA4LDO_LDO_EN, camera4ldo->ldo_en);
	if (ret) {
		CAMERA4LDO_ERR(camera4ldo, "failed to restore LDO_EN: %d\n", ret);
		return ret;
	}

	return 0;
}

static SIMPLE_DEV_PM_OPS(camera4ldo_pm_ops, camera4ldo_suspend, camera4ldo_resume);

static const struct i2c_device_id camera4ldo_i2c_id[] = {
	{ "camera4ldo", 0 },
	{ }
};

MODULE_DEVICE_TABLE(i2c, camera4ldo_i2c_id);

static const struct of_device_id camera4ldo_of_match[] = {
	{ .compatible = "nothing,camera4ldo" },
	{}
};
MODULE_DEVICE_TABLE(of, camera4ldo_of_match);

static struct i2c_driver camera4ldo_i2c_driver = {
	.driver = {
		.name = "camera4ldo",
		.of_match_table = of_match_ptr(camera4ldo_of_match),
		.pm = &camera4ldo_pm_ops,
	},
	.id_table = camera4ldo_i2c_id,
	.probe	= camera4ldo_i2c_probe,
	.remove	= camera4ldo_i2c_remove,
	.shutdown = camera4ldo_shutdown,
};

module_i2c_driver(camera4ldo_i2c_driver);

MODULE_DESCRIPTION("Camera four channel LDO (AW37004/WR1241) regulator driver");
MODULE_LICENSE("GPL");
