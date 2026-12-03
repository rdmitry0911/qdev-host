#!/bin/bash
set -euo pipefail
E=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2217Z
Q=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z/qmetal-68a4f64c0
c++ -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared tests/uniq-vgpu/trust_io_fault.cpp -o "$E/trust-io-fault.so"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread tests/uniq-vgpu/test_gl_trust_io.cpp -o "$E/test-gl-trust-io"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -I"$Q/src" -I"$Q/include" tests/uniq-vgpu/trust_grammar_oracle.cpp -o "$E/trust-grammar-oracle"
c++ --version | head -1
sha256sum tests/uniq-vgpu/trust_io_fault.cpp tests/uniq-vgpu/test_gl_trust_io.cpp \
  tests/uniq-vgpu/trust_grammar_oracle.cpp "$Q/src/unified/qmu_host_channel.h" "$Q/include/avgl/avgl_host_profile.h" \
  "$E/trust-io-fault.so" "$E/test-gl-trust-io" "$E/trust-grammar-oracle"
