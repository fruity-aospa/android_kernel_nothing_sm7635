#include <linux/module.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/fs.h>
#include <linux/nothing_debug_control.h>

static int nt_debug_glink_debug_enable = 0;

static struct proc_dir_entry *root = NULL;
static struct proc_dir_entry *glink_debug_enable_node = NULL;

int get_nt_debug_control_flag(NT_DEBUG_CONTROL_TYPE type)
{
	switch (type) {
		case NT_GLINK_DEBUG:
			return nt_debug_glink_debug_enable;
		default:
			NT_debug_control_info("%s: not support this type(%d)\n", __func__, type);
			break;
	}
	return 0;
}
EXPORT_SYMBOL(get_nt_debug_control_flag);

static ssize_t glink_debug_enable_proc_read(struct file *file,
	char __user *user_buffer, size_t count, loff_t *ppos) {
	char proc_data[2] = {'0', '\0'};

	if (nt_debug_glink_debug_enable)
		proc_data[0] = '1';

	return simple_read_from_buffer(user_buffer, count, ppos, proc_data, strlen(proc_data));
}

static ssize_t glink_debug_enable_proc_write(struct file *file,
	const char __user *user_buffer, size_t count, loff_t *ppos) {
	char buffer[SZ_128] = {0};
	int input_value = 0;
	ssize_t ret;

	ret = simple_write_to_buffer(buffer, sizeof(buffer), ppos, user_buffer, count);
	if (ret < 0) {
		NT_debug_control_err(
			"%s: simple_write_to_buffer fail, ret:%zd\n",
			__func__, ret);
		return ret;
	}

	buffer[ret] = '\0';

	if (sscanf(buffer, "%d", &input_value) == 1) {
		nt_debug_glink_debug_enable = (input_value != 0);
		NT_debug_control_info(
			"%s: input_target_value:%d, nt_debug_glink_debug_enable: %d\n",
			__func__, input_value, nt_debug_glink_debug_enable);
	} else{
		NT_debug_control_info("%s: parsing error\n", __func__);
	}
	return ret;
}

static const struct proc_ops glink_enable_proc_ops = {
	.proc_read = glink_debug_enable_proc_read,
	.proc_write = glink_debug_enable_proc_write,
};

static int __init nt_debug_control_init(void)
{
	if (!root) {
		root = proc_mkdir("nt_debug_control", NULL);
		if (!root) {
			NT_debug_control_err("%s, create root fail\n", __func__);
			return 1;
		}
	}

	if (!glink_debug_enable_node) {
		glink_debug_enable_node = proc_create("nt_glink_debug_enable", 0664, root, &glink_enable_proc_ops);
		if (!glink_debug_enable_node) {
			NT_debug_control_err("%s, create nt_glink_debug_enable fail\n", __func__);
			return 1;
		}
	}

	NT_debug_control_info("%s: done\n", __func__);
	return 0;
}

static void __exit nt_debug_control_exit(void)
{
	if (glink_debug_enable_node) {
		proc_remove(glink_debug_enable_node);
		glink_debug_enable_node = NULL;
	}

	if (root) {
		proc_remove(root);
		root = NULL;
	}

	NT_debug_control_info("%s: done\n", __func__);
}

module_init(nt_debug_control_init);
module_exit(nt_debug_control_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("<BSP_CORE@nothing.tech>");
MODULE_DESCRIPTION("NOTHING Debug Control");