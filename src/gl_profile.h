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
    char fingerprint[GL_PROFILE_STRING];
    char incremental[GL_PROFILE_STRING];
    char kernel_release[GL_PROFILE_STRING];
    char machine[GL_PROFILE_STRING];
};

struct gl_profile {
    uint32_t profile_version;
    const char *target;

    const char *match_product;
    const char *match_model;
    const char *match_fingerprint;
    const char *match_incremental;
    const char *match_kernel_release;
    const char *match_machine;
    const char *match_arch;

    const char *exploit_path;
    uint32_t waiter_core;
    uint32_t consumer_core;
    uint32_t consumer_delay_us;
    uint32_t thumb;
    uint32_t mm_objs;
    uint32_t mm_slab_shift;
    uint32_t kaslr;
    uint32_t stamp_cursor;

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

    uint32_t task_tasks_off;
    uint32_t task_real_cred_off;
    uint32_t task_cred_off;
    uint32_t task_comm_off;
    uint32_t task_prio_off;
    uint32_t task_pi_zero_off;
    uint32_t task_pi_zero_end_off;
    uint32_t task_pi_blocked_off;

    const char *ota_sha256;
    const char *boot_sha256;
    const char *kernel_sha256;
    const char *kernel_config_sha256;
    const char *second_sha256;
    const char *critical_anchors_sha256;
    const char *reference;
    uint64_t kernel_image_base;
    uint32_t kernel_size;
    uint32_t kernel_similarity_ppm;

    uint64_t page_offset;
    uint64_t phys_offset;
    uint64_t phys_load;

    uint64_t leak_text_anchor;
    uint64_t leak_value;
    uint64_t leak_sink;

    uint64_t mm_hardcode;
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
