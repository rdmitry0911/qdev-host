/* L153 U1-A personality fixture (pvg_personality_test.c): linked into a stand-in libmlapi beside stub_a64v_lib.c (every
 * mandatory qmu_* export present, so the production pvg_qmu_vt_bind binds it), it adds the optional
 * qmu_create_extended_with_personality export of QMetal QMU-GUEST-PERSONALITY-01 (include/qmu/qmetal_unified.h, main
 * 4a7520464) as a recorder: each call is counted and its arguments, the record's bytes included, are kept for the test.
 * A boundary double, explicit in scope: no Session, no Vulkan, no guest; it returns an opaque non-NULL pointer that is
 * never dereferenced.  This is not libmlapi and not E2E evidence.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#include <string.h>

#include "qmu/qmetal_unified.h"

unsigned stub_personality_calls;

/* QMetal MAPPER-ADMIT-01: records the callback and the Session it was set on */
int (*stub_mapper_admit)(void *, const qmu_mapper_surface_pub *);
qmu_session *stub_mapper_admit_session;
qmu_status qmu_set_mapper_admit(qmu_session *s, int (*admit)(void *, const qmu_mapper_surface_pub *))
{
    stub_mapper_admit = admit;
    stub_mapper_admit_session = s;
    return QMU_OK;
}

qmu_guest_personality stub_personality_record;
const void *stub_personality_cfg, *stub_personality_cb, *stub_personality_port_cb;
const void *stub_personality_record_ptr;

qmu_session *qmu_create_extended_with_personality(const qmu_extended_config *cfg, const qmu_extended_callbacks *cb,
                                                  const qmu_display_port_callbacks *port_cb,
                                                  const qmu_guest_personality *personality)
{
    stub_personality_calls++;
    stub_personality_cfg = cfg;
    stub_personality_cb = cb;
    stub_personality_port_cb = port_cb;
    stub_personality_record_ptr = personality;
    if (personality) {
        memcpy(&stub_personality_record, personality, sizeof(stub_personality_record));
    } else {
        memset(&stub_personality_record, 0, sizeof(stub_personality_record));
    }
    return (qmu_session *)(void *)&stub_personality_calls;   /* opaque, never dereferenced */
}
