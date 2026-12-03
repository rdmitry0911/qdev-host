// SPDX-License-Identifier: GPL-2.0-or-later
// The reference oracle for the GL trust file grammar (UD1-W1 CH-f r2, QMAC ruling 20261203T114638Z item 1): the QMetal
// Session's own loader and parser, qmu::host_channel::load_trust_file / parse_trust_text (src/unified/qmu_host_channel.h,
// header-only, no Session), compiled against a QMetal tree given by the test (UNIQVGPU_QMETAL_SRC).  For each FILE it
// prints one line:
//   FILE<TAB>OK<TAB>n<TAB><cdhash40>:<flags>[,<cdhash40>:<flags>...]     the rows the Session would serve, file order
//   FILE<TAB>REFUSED<TAB><the Session's error text>                      it would serve nothing
// tests/uniq-vgpu/test_gl_trust_file.py compares uniq-vgpu-gl-trust --check / --keep and uniq-vgpu-mkbundle --gl-trust
// with these verdicts.  Build: c++ -std=c++17 -I$QMETAL/src -I$QMETAL/include trust_grammar_oracle.cpp
#include "unified/qmu_host_channel.h"

#include <cstdio>

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        const qmu::host_channel::TrustList tl = qmu::host_channel::load_trust_file(argv[i]);
        if (!tl.ok) {
            std::printf("%s\tREFUSED\t%s\n", argv[i], tl.error.c_str());
            continue;
        }
        std::printf("%s\tOK\t%zu\t", argv[i], tl.rows.size());
        for (size_t r = 0; r < tl.rows.size(); ++r) {
            std::printf("%s", r ? "," : "");
            for (unsigned b = 0; b < AVGL_HP_TL_CDHASH_BYTES; ++b) std::printf("%02x", tl.rows[r].cdhash[b]);
            std::printf(":%u", tl.rows[r].flags);
        }
        std::printf("\n");
    }
    return 0;
}
