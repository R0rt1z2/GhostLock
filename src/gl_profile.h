#ifndef GL_PROFILE_H
#define GL_PROFILE_H

#include <stddef.h>
#include <stdint.h>

#include "gl_arch.h"

#define GL_PROFILE_SCHEMA 6u
#define GL_PROFILE_STRING 256u

struct gl_runtime {
    char product[GL_PROFILE_STRING];
    char model[GL_PROFILE_STRING];
    char manufacturer[GL_PROFILE_STRING];
    char fingerprint[GL_PROFILE_STRING];
    char incremental[GL_PROFILE_STRING];
    char kernel_release[GL_PROFILE_STRING];
    char machine[GL_PROFILE_STRING];
};

struct gl_profile {
    uint32_t profile_version;
    const char *target;

    struct {
        const char *product;
        const char *model;
        const char *fingerprint;
        const char *incremental;
        const char *kernel_release;
        const char *machine;
        const char *arch;
    } match;

    struct {
        const char *path;
        uint32_t waiter_core;
        uint32_t consumer_core;
        uint32_t consumer_delay_us;
        uint32_t thumb;
        uint32_t mm_objs;
        uint32_t mm_slab_shift;
        uint32_t kaslr;
        uint32_t stamp_cursor;
        uint32_t stamp_sync;
        uint32_t stamp_sweep_fast;
        uint32_t stamp_step;
        uint32_t stamp_pin_budget;
        uint32_t reclaim_lifo;
    } exploit;

    struct {
        uint32_t task_tasks_off;
        uint32_t task_real_cred_off;
        uint32_t task_cred_off;
        uint32_t task_comm_off;
        uint32_t task_prio_off;
        uint32_t task_pi_zero_off;
        uint32_t task_pi_zero_end_off;
        uint32_t task_pi_blocked_off;
        uint32_t task_flags_off;
        uint32_t waiter_size;
        uint32_t waiter_prio_off;
        uint32_t waiter_wake_state_off;
        uint32_t mm_obj_size;
        uint32_t configfs_needs_read_fill_off;
        uint32_t fops_llseek_off;
        uint32_t fops_read_off;
        uint32_t fops_write_off;
        uint32_t fops_ioctl_off;
        uint32_t fops_compat_ioctl_off;
        uint32_t fops_mmap_off;
        uint32_t fops_open_off;
        uint32_t fops_release_off;
        uint32_t ldisc_slot;
        uint32_t ldisc_num_off;
        uint32_t ldisc_ioctl_off;
        uint32_t lock_anchor_stride;
        uint32_t lock_anchor_bytes;
        uint32_t mcast_copy_size;
        uint32_t mcast_waiter_off;
        uint32_t stamp_method;
        uint32_t stamp_nfds;
    } layout;

    struct {
        uint64_t init_task;
        uint64_t pi_task;
        uint64_t ashmem_fops;
        uint64_t ashmem_misc_fops;
        uint64_t ashmem_open;
        uint64_t ashmem_release;
        uint64_t ashmem_ioctl;
        uint64_t ashmem_mmap;
        uint64_t configfs_read_file;
        uint64_t configfs_write_file;
        uint64_t selinux_enforcing;
        uint64_t tty_ldiscs;
        uint64_t ldisc_call_gadget;
        uint64_t zero_word_gadget;
        uint64_t prepare_kernel_cred;
        uint64_t commit_creds;
        uint64_t init_cred;
        uint64_t lock_anchor_base;
        uint64_t write_scratch;
        uint64_t kernel_image_base;
        uint64_t page_offset;
        uint64_t phys_offset;
        uint64_t phys_load;
        uint64_t leak_text_anchor;
        uint64_t leak_value;
        uint64_t leak_sink;
        uint64_t mm_hardcode;
        uint64_t bootid_data;
        uint64_t scratch_base;
    } addr;

    struct {
        const char *ota_sha256;
        const char *boot_sha256;
        const char *kernel_sha256;
        const char *kernel_config_sha256;
        const char *second_sha256;
        const char *critical_anchors_sha256;
        const char *reference;
        uint32_t kernel_size;
        uint32_t kernel_similarity_ppm;
    } analysis;
};

extern const struct gl_profile gl_embedded_profiles[];
extern const unsigned gl_embedded_profile_count;

int gl_runtime_read(struct gl_runtime *runtime, char *error, size_t error_size);
int gl_profile_select(const char *forced_target, const struct gl_runtime *runtime,
                         struct gl_profile *profile, char *error, size_t error_size);
void gl_profile_print(const struct gl_profile *profile,
                         const struct gl_runtime *runtime);
void gl_runtime_print(const struct gl_runtime *runtime);
void gl_profile_explain(const struct gl_runtime *runtime);
void gl_profile_list(void);

#endif
