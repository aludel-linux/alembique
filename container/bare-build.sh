#!/bin/bash
# Builds alm where there is no cmake, a stage3 for example: the shell and g++ are enough.
#   container/bare-build.sh SOURCE OUT [JOBS]
# Makes OUT/{alembique,alm,alm-look,aludel-install} and the unit tests. What belongs to which program is read from CMakeLists.txt.
set -euo pipefail
src=$(cd "${1:?SOURCE}" && pwd); mkdir -p "${2:?OUT}/o"; out=$(cd "$2" && pwd); jobs=${3:-$(nproc)}
list=$src/CMakeLists.txt
text() { printf '%s' "$1"; cat "$src/$2"; printf '%s' "$3"; } # a file of the project as a string inside of the program
{ text 'namespace rp { const char* ebuild_script() { return R"RPSCRIPT(' sh/ebuild.bash ')RPSCRIPT"; } }'; echo; } > "$out/script.cpp"
{ text 'namespace rp { const char* exheres_script() { return R"RPSCRIPT(' sh/exheres.bash ')RPSCRIPT"; }'
	text ' namespace exheres { const char* name_table() { return R"RPNAMES(' data/exherbo-names ')RPNAMES"; } } }'; echo; } > "$out/exherbo.cpp"
{ text 'namespace rp { const char* aur_name_table() { return R"RPNAMES(' data/aur-names ')RPNAMES"; } }'; echo; } > "$out/names.cpp"
mapfile -t core < <(grep -oE 'src/[a-z]+\.cpp' "$list" | grep -vx src/main.cpp | sort -u)
mapfile -t made < <(grep -oE 'CMAKE_BINARY_DIR}/[a-z]+\.cpp' "$list" | sed 's,.*/,,' | sort -u)
# name and source of each program, but not of those that only the finished system has
mapfile -t programs < <(sed -nE 's/^add_executable\(([a-z_-]+) (EXCLUDE_FROM_ALL )?([a-z/]+\.cpp)\)$/\1 \3/p' "$list" | grep -vE '^(assay|husk) ')
((${#core[@]} > 30 && ${#made[@]} == 3 && ${#programs[@]} > 9)) || { echo "CMakeLists.txt does not look as expected" >&2; exit 1; }
export flags="-std=c++23 -O2 -D_GLIBCXX_ASSERTIONS -pthread -I$src/src"
{
	for f in "${core[@]}"; do printf '%s\0%s\0' "$src/$f" "$out/o/${f//\//_}.o"; done
	for f in "${made[@]}"; do [[ -f $out/$f ]] || { echo "nothing makes $f here" >&2; exit 1; }; printf '%s\0%s\0' "$out/$f" "$out/o/$f.o"; done
	for p in "${programs[@]}"; do printf '%s\0%s\0' "$src/${p#* }" "$out/o/${p% *}.main.o"; done
} | xargs -0 -n 2 -P "$jobs" bash -c '${CXX:-g++} $flags -c "$0" -o "$1" || exit 255'
rm -f "$out/core.a"; objects=(); for f in "${core[@]//\//_}" "${made[@]}"; do objects+=("$out/o/$f.o"); done
ar rcs "$out/core.a" "${objects[@]}"
printf '%s\0' "${programs[@]% *}" | xargs -0 -I{} -P "$jobs" sh -c '${CXX:-g++} -pthread -o "$1/$2" "$1/o/$2.main.o" "$1/core.a" || exit 255' _ "$out" {}
ln -sf alembique "$out/alm"; ln -sf alembique "$out/alm-look"
