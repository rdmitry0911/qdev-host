#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build and run the GL path/publication CLI contracts in disposable storage.
set -eu
repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd -P)
scratch=$(mktemp -d "${TMPDIR:-/tmp}/gl-native-contracts.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
cd "$repo_dir"
# CXX may include a compiler wrapper or flags, as in the repository Makefile.
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror \
    tests/uniq-vgpu/test_gl_path_identity_native.cpp -o "$scratch/path-test"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared \
    tests/uniq-vgpu/gl_publication_fault_native.cpp -o "$scratch/publication-fault.so"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
    tests/uniq-vgpu/test_gl_publication_native.cpp -o "$scratch/publication-test"
"$scratch/path-test"
"$scratch/publication-test" "$scratch/publication-fault.so"
