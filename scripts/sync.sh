#!/bin/bash
# Rebase the patch stack (branch `bluevisor`) onto the newest upstream hrev.
#
# The stack's base is recorded by its tag: bv-hrevN = the stack on top of hrevN.
# On success this pushes the rebased branch, the new hrevN and bv-hrevN tags,
# and upstream's master to the fork's master. On a conflict it opens an issue
# and changes nothing.
#
# Env: GH_TOKEN, REPO (owner/name), WANT (optional hrev number), GITHUB_OUTPUT.
set -euo pipefail
: "${GH_TOKEN:?}" "${REPO:?}"
GITHUB_OUTPUT=${GITHUB_OUTPUT:-/dev/null}
GITHUB_STEP_SUMMARY=${GITHUB_STEP_SUMMARY:-/dev/null}
UPSTREAM=https://review.haiku-os.org/haiku

# latest <remote> <prefix>: highest N among refs/tags/<prefix>N
latest() {
	git ls-remote --tags "$1" "refs/tags/$2*" \
		| sed -n "s|.*refs/tags/$2\([0-9][0-9]*\)$|\1|p" | sort -n | tail -1
}

rm -rf haiku && git init -q haiku && cd haiku
git config user.name "John Zheng"
git config user.email "bluevisor@gmail.com"
git remote add origin "https://x-access-token:$GH_TOKEN@github.com/$REPO.git"
git remote add upstream "$UPSTREAM"

OLD=$(latest origin bv-hrev)
NEW=${WANT:-$(latest upstream hrev)}
echo "Stack is on hrev$OLD; target is hrev$NEW."
if [ "$NEW" -le "$OLD" ]; then
	echo "Up to date." | tee -a "$GITHUB_STEP_SUMMARY"
	echo "result=current" >> "$GITHUB_OUTPUT"
	exit 0
fi

git fetch -q --no-tags origin \
	"refs/heads/bluevisor:refs/remotes/origin/bluevisor" \
	"refs/tags/hrev$OLD:refs/tags/hrev$OLD"
git fetch -q --no-tags upstream \
	"refs/tags/hrev$NEW:refs/tags/hrev$NEW" \
	"refs/heads/master:refs/remotes/upstream/master"
TIP=$(git rev-parse origin/bluevisor)
BEFORE=$(git log --reverse --format=%s "hrev$OLD..$TIP")
git checkout -q -b bluevisor "$TIP"

if ! git rebase --onto "hrev$NEW" "hrev$OLD" bluevisor > ../rebase.log 2>&1; then
	STOPPED=$(git log -1 --format='%h %s' REBASE_HEAD 2>/dev/null || echo "(unknown)")
	FILES=$(git diff --name-only --diff-filter=U | sed 's/^/- /')
	git rebase --abort || true
	TITLE="Patch stack does not apply on hrev$NEW"
	BODY=$(printf 'The weekly sync stopped at:\n\n    %s\n\nConflicting files:\n%s\n\nThe branch is still on hrev%s. Fix the commit by hand: rebase `bluevisor` onto `hrev%s` (from %s), resolve, tag `bv-hrev%s`, push both, then run the "Build x86_64" workflow.\n' \
		"$STOPPED" "$FILES" "$OLD" "$NEW" "$UPSTREAM" "$NEW")
	if [ -z "$(gh issue list -R "$REPO" --state open --search "\"$TITLE\" in:title" --json number -q '.[].number')" ]; then
		gh issue create -R "$REPO" --title "$TITLE" --body "$BODY"
	fi
	printf '%s\n\n%s\n' "$TITLE" "$BODY" >> "$GITHUB_STEP_SUMMARY"
	echo "result=conflict" >> "$GITHUB_OUTPUT"
	exit 1
fi

AFTER=$(git log --reverse --format=%s "hrev$NEW..bluevisor")
git tag "bv-hrev$NEW"
git push -q --force-with-lease="bluevisor:$TIP" origin bluevisor \
	"refs/tags/hrev$NEW" "refs/tags/bv-hrev$NEW"
git push -q --force origin "refs/remotes/upstream/master:refs/heads/master"

{
	echo "Rebased the stack from hrev$OLD to hrev$NEW: $(echo "$AFTER" | grep -c .) commits."
	# a commit upstream already has is dropped by the rebase
	GONE=$(comm -23 <(echo "$BEFORE" | sort) <(echo "$AFTER" | sort))
	[ -z "$GONE" ] || printf '\nNo longer needed (upstream has them):\n%s\n' "$(echo "$GONE" | sed 's/^/- /')"
} | tee -a "$GITHUB_STEP_SUMMARY"
echo "result=rebased" >> "$GITHUB_OUTPUT"
echo "tag=bv-hrev$NEW" >> "$GITHUB_OUTPUT"
