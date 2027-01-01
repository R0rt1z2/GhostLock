#define _GNU_SOURCE
#include "gl_log.h"
#include "gl_profile.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/personality.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>

static void set_error(char *error, size_t error_size, const char *format, ...) {
    if (!error || !error_size)
        return;
    va_list ap;
    va_start(ap, format);
    vsnprintf(error, error_size, format, ap);
    va_end(ap);
}

#ifdef GL_STATIC_LIBC
extern int __system_properties_init(void);

static int property_area_mapped(void) {
    static int attempted;
    if (attempted)
        return 0;
    attempted = 1;
    return __system_properties_init() == 0;
}
#else
static int property_area_mapped(void) { return 0; }
#endif

static int read_property(const char *name, char *destination, size_t destination_size) {
    char value[PROP_VALUE_MAX] = {0};
    int length = __system_property_get(name, value);
    if (length <= 0 && property_area_mapped())
        length = __system_property_get(name, value);
    if (length <= 0 || (size_t)length >= destination_size)
        return 0;
    memcpy(destination, value, (size_t)length + 1);
    return 1;
}

int gl_runtime_read(struct gl_runtime *runtime, char *error, size_t error_size) {
    memset(runtime, 0, sizeof(*runtime));
    if (!read_property("ro.product.device", runtime->product, sizeof(runtime->product)) ||
        !read_property("ro.product.model", runtime->model, sizeof(runtime->model)) ||
        !read_property("ro.build.fingerprint", runtime->fingerprint,
                       sizeof(runtime->fingerprint)) ||
        !read_property("ro.build.version.incremental", runtime->incremental,
                       sizeof(runtime->incremental))) {
        set_error(error, error_size, "required Android build properties are unavailable");
        return 0;
    }
    read_property("ro.product.manufacturer", runtime->manufacturer,
                  sizeof(runtime->manufacturer));
    struct utsname uts;
#if GL_WORD == 8
    int inherited = personality(0xffffffffu);
    if (inherited != -1 && (inherited & PER_MASK) == PER_LINUX32)
        personality((unsigned int)inherited & ~(unsigned int)PER_MASK);
#endif
    if (uname(&uts)) {
        set_error(error, error_size, "uname failed: %s", strerror(errno));
        return 0;
    }
    snprintf(runtime->kernel_release, sizeof(runtime->kernel_release), "%s", uts.release);
    snprintf(runtime->machine, sizeof(runtime->machine), "%s", uts.machine);
    return 1;
}

static int value_matches(const char *expected, const char *actual) {
    if (!strcmp(expected, "*"))
        return 1;
    size_t alen = strlen(actual);
    for (const char *p = expected; *p;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == alen && !strncmp(p, actual, alen))
            return 1;
        if (!comma)
            break;
        p = comma + 1;
    }
    return 0;
}

static int exact_match(const char *expected, const char *actual) {
    return !strcmp(expected, "*") || !strcmp(expected, actual);
}

static int machine_matches(const char *expected, const char *actual) {
    if (!strcmp(expected, actual))
        return 1;
#if GL_WORD == 8
    return !strcmp(expected, "aarch64") && !strcmp(actual, "armv8l");
#else
    return 0;
#endif
}

static int kernel_release_matches(const char *expected, const char *actual) {
    if (!strcmp(expected, actual))
        return 1;
    size_t len = strlen(expected);
    return len > 0 && !strncmp(expected, actual, len) &&
           (actual[len] == '-' || actual[len] == '+');
}

static int profile_matches(const struct gl_profile *profile,
                           const struct gl_runtime *runtime) {
    return value_matches(profile->match.product, runtime->product) &&
           value_matches(profile->match.model, runtime->model) &&
           exact_match(profile->match.fingerprint, runtime->fingerprint) &&
           value_matches(profile->match.incremental, runtime->incremental) &&
           kernel_release_matches(profile->match.kernel_release, runtime->kernel_release) &&
           machine_matches(profile->match.machine, runtime->machine) &&
           !strcmp(profile->match.arch, GL_ARCH_NAME);
}

static int embedded_profile_usable(const struct gl_profile *profile, unsigned index,
                                   char *error, size_t error_size) {
    if (profile->profile_version != GL_PROFILE_SCHEMA) {
        set_error(error, error_size, "embedded profile %u has unsupported version %u", index,
                  profile->profile_version);
        return 0;
    }
    const char *const identity[] = {
        profile->target,            profile->exploit.path,         profile->match.product,
        profile->match.model,       profile->match.fingerprint,    profile->match.incremental,
        profile->match.kernel_release, profile->match.machine,     profile->match.arch,
    };
    for (unsigned i = 0; i < sizeof(identity) / sizeof(identity[0]); i++)
        if (!identity[i] || !identity[i][0]) {
            set_error(error, error_size, "embedded profile %u has a missing identity field",
                      index);
            return 0;
        }
    if (!strcmp(profile->match.product, "*") ||
        !strcmp(profile->match.kernel_release, "*") || !strcmp(profile->match.machine, "*") ||
        !strcmp(profile->match.arch, "*")) {
        set_error(error, error_size, "embedded profile %s wildcards a required identity field",
                  profile->target);
        return 0;
    }
    return 1;
}

int gl_profile_select(const char *forced_target, const struct gl_runtime *runtime,
                         struct gl_profile *profile, char *error, size_t error_size) {
    if (!gl_embedded_profile_count) {
        set_error(error, error_size, "this build embeds no profiles");
        return 0;
    }
    if (forced_target) {
        for (unsigned i = 0; i < gl_embedded_profile_count; i++) {
            const struct gl_profile *candidate = &gl_embedded_profiles[i];
            if (strcmp(candidate->target, forced_target))
                continue;
            if (!embedded_profile_usable(candidate, i, error, error_size))
                return 0;
            if (!profile_matches(candidate, runtime)) {
                set_error(error, error_size, "profile %s does not match this device",
                          forced_target);
                return 0;
            }
            *profile = *candidate;
            return 1;
        }
        set_error(error, error_size, "this build embeds no profile named %s", forced_target);
        return 0;
    }

    unsigned matches = 0;
    for (unsigned i = 0; i < gl_embedded_profile_count; i++) {
        const struct gl_profile *candidate = &gl_embedded_profiles[i];
        if (!embedded_profile_usable(candidate, i, error, error_size))
            return 0;
        if (!profile_matches(candidate, runtime))
            continue;
        matches++;
        *profile = *candidate;
    }
    if (matches == 0) {
        set_error(error, error_size, "no embedded profile matches this device");
        return 0;
    }
    if (matches != 1) {
        set_error(error, error_size, "%u embedded profiles match this device, refusing ambiguity",
                  matches);
        return 0;
    }
    return 1;
}

void gl_profile_print(const struct gl_profile *profile,
                         const struct gl_runtime *runtime) {
    info("build   %s %s", runtime->model, runtime->incremental);
    info("kernel  %s %s", runtime->kernel_release, runtime->machine);
    info("profile %s %s", profile->target, profile->match.arch);
    good("supported");
}

void gl_runtime_print(const struct gl_runtime *runtime) {
    info("device  %s", runtime->product);
    info("model   %s", runtime->model);
    info("build   %s", runtime->fingerprint);
    info("number  %s", runtime->incremental);
    info("kernel  %s %s %s", runtime->kernel_release, runtime->machine, GL_ARCH_NAME);
}

void gl_profile_explain(const struct gl_runtime *runtime) {
    unsigned related = 0;
    for (unsigned i = 0; i < gl_embedded_profile_count; i++) {
        const struct gl_profile *candidate = &gl_embedded_profiles[i];
        if (!value_matches(candidate->match.product, runtime->product))
            continue;
        related++;
        if (strcmp(candidate->match.arch, GL_ARCH_NAME)) {
            info("%s needs the %s binary", candidate->target, candidate->match.arch);
            continue;
        }
        if (!value_matches(candidate->match.model, runtime->model))
            info("%s needs model %s", candidate->target, candidate->match.model);
        if (!kernel_release_matches(candidate->match.kernel_release, runtime->kernel_release))
            info("%s needs kernel %s", candidate->target, candidate->match.kernel_release);
        if (strcmp(candidate->match.machine, runtime->machine))
            info("%s needs machine %s", candidate->target, candidate->match.machine);
        if (!value_matches(candidate->match.incremental, runtime->incremental))
            info("%s needs number %s", candidate->target, candidate->match.incremental);
        if (!exact_match(candidate->match.fingerprint, runtime->fingerprint))
            info("%s needs build %s", candidate->target, candidate->match.fingerprint);
    }
    if (!related)
        info("no embedded profile targets %s", runtime->product);
}

void gl_profile_list(void) {
    printf("%u profiles\n", gl_embedded_profile_count);
    for (unsigned i = 0; i < gl_embedded_profile_count; i++) {
        const struct gl_profile *profile = &gl_embedded_profiles[i];
        printf("%-32s %-6s %-9s %s\n", profile->target, profile->match.arch,
               profile->match.product, profile->match.incremental);
    }
    fflush(stdout);
}
