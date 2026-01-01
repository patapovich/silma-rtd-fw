#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# tools/install-hooks.sh [--remove]
# Installs the local hooks of this clone (never committed: .git/hooks). The hooks directory belongs to the
# repository, not to a work tree: one install covers every 'git worktree' of this clone.
#
# pre-commit: runs 'tools/silma-format --staged' on the staged .c, .h and .s files of the style directories and
# refuses the commit, with the command that fixes it, when one is not in the layout (CONTRIBUTING.md, coding style).
# In a work tree whose branch has no tools/silma-format yet the hook does nothing. When the check cannot run at all
# (no formatter of the pinned version, the build host unreachable) the hook refuses with that message;
# SILMA_HOOK_NOFORMAT=1 lets that one commit through (never a commit with a finding).
#
# commit-msg: refuses a message whose subject line is longer than 72 characters or whose second line is not blank
# (CONTRIBUTING.md, commit messages). Subjects git writes itself (Merge, Revert, fixup!, squash!, amend!) pass.
set -eu
hooks=$(git rev-parse --git-path hooks)
hook=$hooks/pre-commit
msghook=$hooks/commit-msg
mark='silma pre-commit hook (tools/install-hooks.sh)'
msgmark='silma commit-msg hook (tools/install-hooks.sh)'
if [ -e "$hook" ] && ! grep -q "$mark" "$hook"; then
	echo "install-hooks: $hook exists and is not Silma's: left alone" >&2
	exit 1
fi
if [ -e "$msghook" ] && ! grep -q "$msgmark" "$msghook"; then
	echo "install-hooks: $msghook exists and is not Silma's: left alone" >&2
	exit 1
fi
if [ "${1:-}" = --remove ]; then
	rm -f "$hook" "$msghook"
	echo "install-hooks: removed $hook and $msghook"
	exit 0
fi
mkdir -p "$hooks"
cat > "$hook" <<'HOOK'
#!/bin/sh
# silma pre-commit hook (tools/install-hooks.sh): the staged C and assembler files must be in the layout
top=$(git rev-parse --show-toplevel) || exit 0
[ -f "$top/tools/silma-format" ] || exit 0
python3 "$top/tools/silma-format" --staged
rc=$?
[ $rc = 0 ] && exit 0
if [ $rc = 1 ]; then
	echo "pre-commit: commit refused (style is fixed in the same commit; CONTRIBUTING.md, coding style)" >&2
	exit 1
fi
# the check itself could not run (no formatter of the pinned version, build host busy or unreachable)
if [ "${SILMA_HOOK_NOFORMAT:-0}" = 1 ]; then
	echo "pre-commit: format check SKIPPED (SILMA_HOOK_NOFORMAT=1): run 'make format-check' when the formatter is back" >&2
	exit 0
fi
echo "pre-commit: the format check could not run (message above); nothing is known about the layout." >&2
echo "pre-commit: retry, or for THIS case only: SILMA_HOOK_NOFORMAT=1 git commit ...  then 'make format-check' later" >&2
exit 1
HOOK
chmod +x "$hook"
cat > "$msghook" <<'HOOK'
#!/bin/sh
# silma commit-msg hook (tools/install-hooks.sh): subject of at most 72 characters, then a blank line
# (CONTRIBUTING.md, commit messages). $1 = the file with the message.
printf '%s\n' "$(cat "$1")" > "$1.tmp" && mv -f "$1.tmp" "$1"
msg=$(sed '/^# -\{20,\} >8 -\{20,\}$/,$d' "$1" | git stripspace --strip-comments)
subject=$(printf '%s\n' "$msg" | sed -n 1p)
second=$(printf '%s\n' "$msg" | sed -n 2p)
case $subject in
'' | 'Merge '* | 'Revert "'* | 'fixup! '* | 'squash! '* | 'amend! '*) exit 0 ;;
esac
len=$(printf '%s' "$subject" | LC_ALL=C.UTF-8 wc -m)
bad=0
if [ "$len" -gt 72 ]; then
	echo "commit-msg: the subject line has $len characters, at most 72 are allowed:" >&2
	echo "  $subject" | cut -c1-110 >&2
	echo "commit-msg: write 'area: summary' in the imperative; details go into the body after a blank line" >&2
	bad=1
fi
if [ -n "$second" ]; then
	echo "commit-msg: the second line must be blank (subject, blank line, body)" >&2
	bad=1
fi
[ $bad = 0 ] && exit 0
echo "commit-msg: commit refused (CONTRIBUTING.md, commit messages); your text is still in $1" >&2
exit 1
HOOK
chmod +x "$msghook"
echo "install-hooks: installed $hook and $msghook (all work trees of this clone)"
