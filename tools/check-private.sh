#!/bin/sh
# Refuses commits that carry builder-specific data into the shared source:
# Apple team IDs, real bundle IDs in Xcode projects, Xcode's "Created by"
# file headers, and per-user Xcode state. Put signing settings in an ignored
# *.local.xcconfig instead (see apps/Roommate Swift/Config/Roommate.xcconfig).
#
# Install as a pre-commit hook:  ln -s ../../tools/check-private.sh .git/hooks/pre-commit
# Check the whole tree instead:  tools/check-private.sh --all

if [ "$1" = "--all" ]; then
  files=$(git ls-files)
  show() { cat -- "$1"; }
else
  files=$(git diff --cached --name-only --diff-filter=ACMR)
  show() { git show ":$1"; }
fi

fail=0
report() { echo "check-private: $1: $2" >&2; fail=1; }

IFS='
'
for f in $files; do
  case "$f" in
    *xcuserdata/*|*.xcuserstate) report "$f" "per-user Xcode state"; continue ;;
    *.local.xcconfig)            report "$f" "personal signing settings"; continue ;;
    *roommate.properties)        report "$f" "personal app ID and signing key"; continue ;;
  esac
  case "$f" in
    *.pbxproj)
      show "$f" | grep -nE 'DEVELOPMENT_TEAM = [A-Z0-9]+;' >/dev/null &&
        report "$f" "DEVELOPMENT_TEAM set in the project (Xcode's Signing tab writes it here; move it to Config/*.local.xcconfig)"
      show "$f" | grep -nE 'PRODUCT_BUNDLE_IDENTIFIER = ' >/dev/null &&
        report "$f" "PRODUCT_BUNDLE_IDENTIFIER set in the project (keep it in the xcconfig)"
      ;;
    *.swift|*.h|*.m|*.mm)
      show "$f" | head -8 | grep -nE '^//  Created by ' >/dev/null &&
        report "$f" "Xcode 'Created by' header with a personal name"
      ;;
  esac
done

[ $fail -eq 0 ] || echo "check-private: commit refused (see above)" >&2
exit $fail
