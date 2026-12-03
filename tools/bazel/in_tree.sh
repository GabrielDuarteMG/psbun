#!/usr/bin/env bash
# ps5-bun monorepo - run a command in the real source tree of one project.
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   in_tree.sh PROJECT_DIR CMD [ARGS...]     PROJECT_DIR relative to the workspace root
#
# `bazel run` sets BUILD_WORKSPACE_DIRECTORY. Under `bazel test` the workspace root is the
# directory of the file that the runfiles symlink of //:MODULE.bazel points to.
set -euo pipefail
root=${BUILD_WORKSPACE_DIRECTORY:-}
if [[ -z $root ]]; then
    module=${RUNFILES_DIR:-${TEST_SRCDIR:-}}/_main/MODULE.bazel
    [[ -e $module ]] && root=$(dirname -- "$(readlink -f -- "$module")")
fi
if [[ -z $root || ! -f $root/MODULE.bazel ]]; then
    echo 'in_tree: cannot locate workspace' >&2
    exit 2
fi
if [[ $# -lt 2 ]]; then
    echo 'usage: in_tree.sh PROJECT_DIR CMD [ARGS...]' >&2
    exit 2
fi
cd -- "$root/$1"
shift
exec "$@"
