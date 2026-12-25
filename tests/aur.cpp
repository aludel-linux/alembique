// The parts of "alm aur" that work on text alone.
#include "aur.hpp"
#include "shell.hpp"

#include <cstdio>

using namespace rp;
static int checks, failed;
static void same(const std::string& got, const std::string& want, const char* what) {
    ++checks;
    if (got == want) return;
    ++failed;
    std::printf("%s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str());
}
int main() {
    for (auto [a, b] : {std::pair{"1.2.3", "1.2.3"}, {"1.2.r34.gabc1234", "1.2_p34"}, {"1.2.3beta1", "1.2.3_beta1"}, {"2.0rc2", "2.0_rc2"}, {"2.0.rc.2", "2.0_rc2"}, {"1.2_3", "1.2_p3"}, {"1.2+5", "1.2_p5"}, {"r123.abcdef1", "0_p123"},
                        {"20240102", "20240102"}, {"1.0a", "1.0a"}, {"v1.4", "1.4"}, {"3.3.10.r1066.gae548dd", "3.3.10_p1066"}, {"1.0_alpha2", "1.0_alpha2"}, {"foo", ""}})
        same(convert_version(a), b, a);
    std::vector<std::string> f;
    auto body = [&](const char* t) { return convert_body(t, 1, f); };
    same(body("\n  cd foo\n  make\n"), "\tcd foo || die\n\temake\n", "simple");
    same(body("  cp a b # it's\n"), "\tcp a b || die  # it's\n", "comment with a quote");
    same(body("  [[ -f x ]] && rm x\n"), "\t[[ -f x ]] && rm x\n", "a test in front keeps its meaning");
    same(body("  cp a b || true\n"), "\tcp a b || true\n", "an alternative stays");
    same(body("  cp a b || return 1\n"), "\tcp a b || die\n", "return becomes die");
    same(body("  _x=1\n  y=$(date)\n"), "\t_x=1\n\ty=$(date) || die\n", "assignments");
    same(body("  if [ -f a ]; then\n    cp a b\n  fi\n"), "\tif [ -f a ]; then\n\t\tcp a b || die\n\tfi\n", "if");
    same(body("  for i in 1 2; do cp $i b; done\n"), "\tfor i in 1 2; do cp $i b || die; done\n", "for on one line");
    same(body("  case $a in\n    x) cp a b ;;\n  esac\n"), "\tcase $a in\n\t\tx) cp a b || die ;;\n\tesac\n", "case");
    same(body("  cat > x <<EOF\n  rm }\nEOF\n  cp a b\n"), "\tcat > x <<EOF || die\n  rm }\nEOF\n\tcp a b || die\n", "here-document");
    same(body("  cmake -B b \\\n    -DX=1\n"), "\tcmake -B b \\\n\t\t-DX=1 || die\n", "a command on two lines");
    same(body("  ./configure --prefix=/usr\n"), "\teconf --prefix=/usr\n", "configure");
    same(body("  (cd a; cp b c)\n"), "\t( cd a || die; cp b c || die ) || die\n", "subshell");
    same(body("  a |\n    b\n"), "\ta |\n    b || die\n", "a pipe over two lines");
    same(body("  echo x > y\n  echo x\n"), "\techo x > y || die\n\techo x\n", "echo to a file");
    auto it = shell_items("a=1 # c'\nb=(x\n 'y)' )\nf() {\n  echo \"}\" # }\n  g ${a}\n}\nif x; then\n c=1\nfi\nfunction h { :; }\n");
    std::string s;
    for (auto& i : it) s += std::to_string(int(i.kind)) + i.name + ";";
    same(s, "0a;0b;1f;2if;1h;", "top level");
    same(it.size() > 2 ? it[2].text : "", "\n  echo \"}\" # }\n  g ${a}\n", "text of a function");
    ++checks, failed += !shell_uses("x ${abc%.*} $de", "abc") || shell_uses("x \\$abc", "abc");
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
