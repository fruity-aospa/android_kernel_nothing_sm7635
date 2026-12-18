#ifndef NOTHING_DEBUG_CONTROL_H
#define NOTHING_DEBUG_CONTROL_H

#include <linux/printk.h>

#define NT_debug_control_info(fmt, arg...) \
    pr_info("[nt_debug_control] " fmt, ##arg)

#define NT_debug_control_err(fmt, arg...) \
    pr_err("[nt_debug_control] " fmt, ##arg)

typedef enum {
	NT_GLINK_DEBUG,
	NT_DEBUG_UNKNOWN,
} NT_DEBUG_CONTROL_TYPE;

int get_nt_debug_control_flag(NT_DEBUG_CONTROL_TYPE type);

#endif