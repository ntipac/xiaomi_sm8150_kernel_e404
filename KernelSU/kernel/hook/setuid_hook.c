#include <linux/compiler.h>
#include <linux/version.h>
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 11, 0)
#include <linux/sched/signal.h>
#endif
#include <linux/slab.h>
#include <linux/task_work.h>
#include <linux/thread_info.h>
#include <linux/seccomp.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/uidgid.h>

#include "policy/app_profile.h"
#include "policy/allowlist.h"
#include "policy/app_profile.h"
#include "hook/setuid_hook.h"
#include "klog.h" // IWYU pragma: keep
#include "manager/manager_identity.h"
#include "infra/seccomp_cache.h"
#include "supercall/supercall.h"
#include "hook/hook_manager.h"
#include "feature/kernel_umount.h"
#include "compat/kernel_compat.h"

#ifdef CONFIG_KSU_SUSFS
#include <linux/cred.h>
#include <linux/susfs.h>
#include <linux/susfs_def.h>
#include <linux/workqueue.h>
#include "ksu.h"
#include "selinux/selinux.h"
#endif

#ifdef CONFIG_KSU_SUSFS
static inline bool is_zygote_isolated_service_uid(uid_t uid)
{
	uid %= 100000;
	return uid >= 99000 && uid < 100000;
}

static inline bool is_zygote_normal_app_uid(uid_t uid)
{
	uid %= 100000;
	return uid >= 10000 && uid < 20000;
}

extern struct work_struct susfs_extra_works;
#ifdef CONFIG_KSU_SUSFS_TRY_UMOUNT
extern void susfs_try_umount(uid_t uid);
#endif

struct susfs_handle_setuid_tw {
	struct callback_head cb;
};

static void susfs_handle_setuid_tw_func(struct callback_head *cb)
{
	struct susfs_handle_setuid_tw *tw =
		container_of(cb, struct susfs_handle_setuid_tw, cb);

	if (ksu_cred) {
		const struct cred *saved = override_creds(ksu_cred);
		revert_creds(saved);
	}
	kfree(tw);
}

static void ksu_handle_extra_susfs_work(void)
{
	struct susfs_handle_setuid_tw *tw;

	if (!ksu_cred)
		return;

	tw = kzalloc(sizeof(*tw), GFP_ATOMIC);
	if (!tw) {
		pr_err("susfs: not enough memory for deferred work\n");
		return;
	}

	if (!schedule_work(&susfs_extra_works)) {
		kfree(tw);
		return;
	}

	tw->cb.func = susfs_handle_setuid_tw_func;
	if (task_work_add(current, &tw->cb, TWA_RESUME)) {
		kfree(tw);
		pr_err("susfs: failed to add deferred setuid task_work\n");
	}
}
#endif /* CONFIG_KSU_SUSFS */

/* XEN-SUSFS-KSUN-COMPAT: setuid runtime */
int ksu_handle_setresuid(uid_t old_uid, uid_t new_uid)
{
    // We only process zygote-originated UID transitions for SUSFS.
#ifdef CONFIG_KSU_SUSFS
    if (!is_zygote(current_cred()))
        return 0;
#endif

    pr_info("handle_setresuid from %d to %d\n", old_uid, new_uid);

    if (unlikely(is_uid_manager(new_uid))) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
        if (current->seccomp.mode == SECCOMP_MODE_FILTER && current->seccomp.filter) {
            ksu_seccomp_allow_cache(current->seccomp.filter, __NR_reboot);
        }
#else
        disable_seccomp();
#endif

#ifdef KSU_KPROBES_HOOK
        ksu_set_task_tracepoint_flag(current);
#endif
        pr_info("install fd for manager: %d\n", new_uid);
        ksu_install_fd();
        return 0;
    }

#ifdef CONFIG_KSU_SUSFS
    /*
     * Match the legacy SUSFS flow: isolated service UIDs need isolation too,
     * while normal app UIDs are processed when the global KSU policy requests
     * mount isolation. Run these before ordinary allowlist handling.
     */
    if (is_zygote_isolated_service_uid(new_uid) ||
        (is_zygote_normal_app_uid(new_uid) && ksu_uid_should_umount(new_uid)))
        goto do_susfs_umount;
#endif

    if (ksu_is_allow_uid_for_current(new_uid)) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
        if (current->seccomp.mode == SECCOMP_MODE_FILTER && current->seccomp.filter) {
            ksu_seccomp_allow_cache(current->seccomp.filter, __NR_reboot);
        }
#else
        disable_seccomp();
#endif

#ifdef KSU_KPROBES_HOOK
        ksu_set_task_tracepoint_flag(current);
#endif
    } else {
#ifdef KSU_KPROBES_HOOK
        ksu_clear_task_tracepoint_flag_if_needed(current);
#endif
    }

#ifndef CONFIG_KSU_SUSFS
    ksu_handle_umount(old_uid, new_uid);
#endif
    return 0;

#ifdef CONFIG_KSU_SUSFS
do_susfs_umount:
#ifdef CONFIG_KSU_SUSFS_TRY_UMOUNT
    susfs_try_umount(new_uid);
#else
    ksu_handle_umount(old_uid, new_uid);
#endif
    ksu_handle_extra_susfs_work();
    susfs_set_current_proc_umounted();
    return 0;
#endif
}
void __init ksu_setuid_hook_init(void)
{
	ksu_kernel_umount_init();
}

void __exit ksu_setuid_hook_exit(void)
{
	pr_info("ksu_core_exit\n");
	ksu_kernel_umount_exit();
}