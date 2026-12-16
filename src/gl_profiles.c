#include "gl_profile.h"

const struct gl_profile gl_embedded_profiles[] = {
#include "devices/almond.h"
#include "devices/anna.h"
#include "devices/brandenburg.h"
#include "devices/cheyne.h"
#include "devices/duckie.h"
#include "devices/hazel.h"
#include "devices/juliana.h"
#include "devices/raven.h"
#include "devices/ginza.h"
};

const unsigned gl_embedded_profile_count =
    (unsigned)(sizeof(gl_embedded_profiles) / sizeof(gl_embedded_profiles[0]));
