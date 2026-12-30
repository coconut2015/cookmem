#!/bin/bash
#
# Copyright (c) 2026 Heng Yuan
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
# Generates the documentation of all versions, as it is published on GitHub Pages:
#
#   <output directory>/         the files in this directory (development version)
#   <output directory>/1.7.0/   the release v1.7.0, and the same for all later ones
#
# Usage: ./docsite.sh [output directory]
#
# The default output directory is docs.  An older site there is deleted.  The releases
# are the git tags, so a shallow clone does not have them.  It needs Doxygen, Graphviz
# and CMake.

set -e -o pipefail

# The first release that is published.
FIRST_RELEASE=1.7.0
SITE_URL=https://coconut2015.github.io/cookmem/

SOURCE=$(cd "$(dirname "$0")" && pwd)
OUTPUT=${1:-$SOURCE/docs}

# Only replace the output of Doxygen, not a directory given by mistake.
if [ -e "$OUTPUT" ] && [ ! -f "$OUTPUT/doxygen.css" ] &&
	{ [ ! -d "$OUTPUT" ] || [ -n "$(ls -A "$OUTPUT")" ]; }; then
	echo "$OUTPUT exists and is not a generated site." >&2
	exit 1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
case "$WORK" in
	*[[:space:]]*)
		# Doxygen would split the paths of some files.
		echo "TMPDIR must not have spaces: $WORK" >&2
		exit 1
	;;
esac

# The newest release is first.  Sorting puts FIRST_RELEASE before all that are kept.
RELEASES=$( { git -C "$SOURCE" tag -l 'v[0-9]*' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' || true; } |
	sed 's/^v//' | sort -V | sed -n "/^$FIRST_RELEASE\$/,\$p" | sort -rV)
if [ -z "$RELEASES" ]; then
	echo "The tag v$FIRST_RELEASE is missing.  Get the tags with: git fetch --tags" >&2
	exit 1
fi

# Print the menu with all versions.  $1 is the path from a page to the site.
menu ()
{
	local release
	local note=" (latest release)"
	echo "    <tab type=\"usergroup\" visible=\"yes\" title=\"Versions\">"
	echo "      <tab type=\"user\" visible=\"yes\" url=\"$1index.html\" title=\"Development version\"/>"
	for release in $RELEASES; do
		echo "      <tab type=\"user\" visible=\"yes\" url=\"$1$release/index.html\" title=\"$release$note\"/>"
		note=
	done
	echo "    </tab>"
}

# Generate one version: <source directory> <name> <version to show> <path to the site>
generate ()
{
	local build="$WORK/$2"
	echo "Generating the documentation: $3"
	# Doxygen uses paths relative to the source, so build in a directory in it.
	mkdir -p "$1/doc"
	cmake -S "$1" -B "$1/doc" -DCMAKE_BUILD_TYPE=Release -DBUILD_DOC=1 > "$build.log" ||
		{ cat "$build.log" >&2; return 1; }
	doxygen -l "$build.xml"
	menu "$4" > "$build.menu"
	sed -i "/<navindex>/r $build.menu" "$build.xml"
	{
		cat "$1/doc/Doxyfile"
		echo "PROJECT_NUMBER = \"$3\""
		echo "LAYOUT_FILE = \"$build.xml\""
		echo "OUTPUT_DIRECTORY = \"$build\""
		echo "QUIET = YES"
	} > "$build.doxyfile"
	mkdir "$build"
	(cd "$1/doc" && doxygen "$build.doxyfile")
	# The README has links to the published site.  Stay in the same version, except
	# for links to a certain version.
	find "$build/html" -name '*.html' -exec sed -i \
		-e "s|href=\"$SITE_URL\"|href=\"index.html\"|g" \
		-e "s|href=\"$SITE_URL\([^0-9]\)|href=\"\1|g" {} +
}

# Generate the development version from a copy, so that no build files stay here.
mkdir "$WORK/source"
(cd "$SOURCE" && git ls-files -z --cached | tar cf - --null -T -) | tar xf - -C "$WORK/source"
generate "$WORK/source" development "development version" ""

for release in $RELEASES; do
	mkdir "$WORK/source-$release"
	git -C "$SOURCE" archive "v$release" | tar xf - -C "$WORK/source-$release"
	generate "$WORK/source-$release" "$release" "$release" "../"
done

rm -rf "$OUTPUT"
mkdir -p "$(dirname "$OUTPUT")"
mv "$WORK/development/html" "$OUTPUT"
for release in $RELEASES; do
	mv "$WORK/$release/html" "$OUTPUT/$release"
done
echo "The documentation is in $OUTPUT"
