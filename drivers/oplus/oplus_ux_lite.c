// SPDX-License-Identifier: GPL-2.0
/*
 * ColorOS SchedAssist interface for the RE404 4.14 kernel ("UX-lite").
 *
 * ColorOS marks UI, render, input and audio threads as UX through
 * /proc/<pid>/task/<tid>/ux_state and the sched_assist proc files. The
 * OnePlus kernels act on that with their own scheduler; here a UX thread
 * gets a per-task uclamp.min floor instead, so it is placed and clocked
 * like a busy task as soon as it wakes. Clearing the state drops the floor.
 *
 * /proc/oplus_binder/ux_flag and the sched_assist ioctl paths are accepted
 * so SchedAssist stops failing, but binder inheritance is not modelled.
 */
#define pr_fmt(fmt) "oplus_ux_lite: " fmt

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/cred.h>
#include <linux/string.h>
#include <uapi/linux/sched/types.h>

static unsigned int ux_util_min = 307;	/* ~30% of 1024 */
module_param(ux_util_min, uint, 0644);
static bool ux_enabled = true;
module_param(ux_enabled, bool, 0644);

static int ux_apply(struct task_struct *p, unsigned int min)
{
	struct sched_attr attr = {
		.size		= sizeof(attr),
		.sched_flags	= SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN,
		.sched_util_min	= min,
	};

	if (!p || (p->flags & PF_KTHREAD))
		return -EINVAL;
	return sched_setattr_nocheck(p, &attr);
}

int oplus_ux_set_state(struct task_struct *p, int state)
{
	if (!ux_enabled)
		return 0;
	return ux_apply(p, state > 0 ? min_t(unsigned int, ux_util_min, 1024) : 0);
}

int oplus_ux_get_state(struct task_struct *p)
{
#ifdef CONFIG_UCLAMP_TASK
	return p->uclamp_req[UCLAMP_MIN].value >= ux_util_min ? 1 : 0;
#else
	return 0;
#endif
}

static int ux_set_pid(pid_t pid, int state)
{
	struct task_struct *p;
	int ret = -ESRCH;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (p) {
		ret = oplus_ux_set_state(p, state);
		put_task_struct(p);
	}
	return ret;
}

/* "pid state", "pid,state" or "pid:state"; a bare pid means UX on */
static ssize_t ux_task_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[64];
	int pid = 0, state = 1, n;

	if (from_kuid(&init_user_ns, current_euid()) >= 10000)
		return -EPERM;
	if (count >= sizeof(buf))
		count = sizeof(buf) - 1;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';
	strreplace(buf, ',', ' ');
	strreplace(buf, ':', ' ');
	n = sscanf(buf, "%d %d", &pid, &state);
	if (n >= 1 && pid > 0)
		ux_set_pid(pid, state);
	return count;
}

static ssize_t sink_write(struct file *file, const char __user *ubuf,
			  size_t count, loff_t *ppos)
{
	return count;
}

static long sink_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return 0;
}

static int empty_show(struct seq_file *m, void *v)
{
	return 0;
}

static int empty_open(struct inode *inode, struct file *file)
{
	return single_open(file, empty_show, NULL);
}

static const struct file_operations ux_task_fops = {
	.open		= empty_open,
	.read		= seq_read,
	.write		= ux_task_write,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static const struct file_operations sink_fops = {
	.open		= empty_open,
	.read		= seq_read,
	.write		= sink_write,
	.unlocked_ioctl	= sink_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= sink_ioctl,
#endif
	.llseek		= seq_lseek,
	.release	= single_release,
};

static int __init oplus_ux_lite_init(void)
{
	struct proc_dir_entry *sched, *sa, *audio, *binder;

	sched = proc_mkdir("oplus_scheduler", NULL);
	sa = sched ? proc_mkdir("sched_assist", sched) : NULL;
	if (sa) {
		proc_create("ux_task", 0666, sa, &ux_task_fops);
		proc_create("ux_task_app", 0666, sa, &ux_task_fops);
		proc_create("im_flag", 0666, sa, &sink_fops);
		proc_create("im_flag_app", 0666, sa, &sink_fops);
		proc_create("ddl_task", 0666, sa, &sink_fops);
		audio = proc_mkdir("audio", sa);
		if (audio)
			proc_create("status", 0666, audio, &sink_fops);
	}
	binder = proc_mkdir("oplus_binder", NULL);
	if (binder)
		proc_create("ux_flag", 0666, binder, &sink_fops);
	pr_info("ready, ux uclamp.min %u\n", ux_util_min);
	return 0;
}
late_initcall(oplus_ux_lite_init);
