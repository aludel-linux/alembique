// Kernels, how they are built, and what starts them, on one screen. This program only looks; every change is
// a call of "alm kernel", which shows what it will do and asks.
#include "kernels.hpp"
#include "screen.hpp"

#include <algorithm>
#include <ctime>
#include <sys/ioctl.h>

using namespace rp;
using namespace rp::tui;
using namespace rp::kernel;
namespace {
enum View { Here, Offers, Tuning, Mine, Menu, Sched, Views };
const char* const view_names[] = {"Kernels", "To install", "Settings", "Patches", "Boot", "Scheduler"};
struct Row {
    std::string key, text[4];
    std::string tone; // an escape sequence
    bool marked = false;
};
struct Column {
    const char* name;
    int width; // 0: what is left
    bool right = false;
};
const std::vector<Column> columns[] = {
    {{"kernel", 0}, {"state", 10}, {"size", 9, true}, {"built", 11, true}},
    {{"package", 0}, {"for you", 14}, {"newest", 14}, {"what", 9}},
    {{"setting", 13}, {"value", 12}, {"what it is", 0}, {"", 0}},
    {{"patch", 0}, {"", 4}, {"files", 6, true}, {"for", 30}},
    {{"entry", 0}, {"starts", 14}, {"", 0}, {"", 0}},
    {{"scheduler", 14}, {"", 9}, {"good at", 0}, {"", 0}},
};
std::string day(int64_t t) {
    if (!t) return "";
    char b[16];
    std::time_t x = t;
    std::tm tm;
    localtime_r(&x, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}

class Desk {
public:
    Desk() { load(); }
    int run() {
        Terminal term;
        for (;;) {
            draw();
            std::string k = Terminal::key();
            if (k == "q!") return 0;
            if (k.empty()) continue;
            message_.clear();
            if (!asking_.empty()) {
                if (k == "\r") {
                    std::string what = asking_, v(trim(typed_));
                    asking_.clear();
                    if (!v.empty() || what == "value") answer(term, what, v);
                } else if (k == "esc" || k == "\003") asking_.clear();
                else if (k == "\177" || k == "\b") {
                    while (!typed_.empty() && (typed_.back() & 0xc0) == 0x80) typed_.pop_back();
                    if (!typed_.empty()) typed_.pop_back();
                } else if (k == "\025") typed_.clear();
                else if (is_text(k)) typed_ += k;
                continue;
            }
            if (k == "q" || k == "\003") {
                if (changed_.empty() || leaving_) return 0;
                leaving_ = true, message_ = "Settings were changed but not written. s writes them, q again throws them away.";
                continue;
            }
            leaving_ = false;
            if (k == "?") help_ = !help_;
            else if (k == "esc") help_ = false;
            else if (k == "up" || k == "k") move(-1);
            else if (k == "down" || k == "j") move(1);
            else if (k == "pgup") move(-page_);
            else if (k == "pgdn") move(page_);
            else if (k == "home" || k == "g") move(-1 << 20);
            else if (k == "end" || k == "G") move(1 << 20);
            else if (k == "\t") go(View((view_ + 1) % Views));
            else if (k == "backtab") go(View((view_ + Views - 1) % Views));
            else if (k.size() == 1 && k[0] >= '1' && k[0] < '1' + Views) go(View(k[0] - '1'));
            else act(term, k);
        }
    }

private:
    std::optional<Config> cfg_;
    std::optional<Installed> inst_;
    std::vector<Kernel> kernels_;
    std::vector<Patch> patches_;
    Boot boot_;
    std::vector<Remark> remarks_;
    Settings set_;
    Scheduler sched_;
    size_t mode_ = 0; // of scheduler_modes()
    std::map<std::string, std::string> changed_; // hz -> 1000, or "" for one that is forgotten
    std::array<std::vector<Row>, Views> rows_;
    std::array<int, Views> cur_{}, top_{};
    View view_ = Here;
    bool help_ = false, offers_ready_ = false, leaving_ = false;
    std::string message_, asking_, prompt_, typed_, subject_;
    int page_ = 10;

    Row* at() { return rows_[view_].empty() ? nullptr : &rows_[view_][size_t(cur_[view_])]; }
    void move(int by) { cur_[view_] = std::clamp(cur_[view_] + by, 0, std::max(0, int(rows_[view_].size()) - 1)); }
    const Kernel* kernel() {
        for (auto& k : kernels_)
            if (at() && k.name() == at()->key) return &k;
        return nullptr;
    }
    void load() {
        Config::may_lack_repository = true; // nothing is offered then, the rest works
        cfg_.emplace("");
        Config::may_lack_repository = false;
        inst_.emplace(*cfg_);
        kernels_ = inventory(*cfg_, *inst_);
        patches_ = patches(*cfg_);
        boot_ = boot(*cfg_, kernels_);
        remarks_ = check(*cfg_, kernels_, boot_, *inst_);
        set_ = Settings::load(*cfg_);
        for (int v = 0; v < Views; ++v)
            if (v != Offers) rows_[size_t(v)].clear();
        for (auto& k : kernels_) {
            Row r;
            r.key = r.text[0] = k.name(), r.text[1] = k.state(), r.text[2] = human(k.size()), r.text[3] = day(k.built);
            if (std::any_of(boot_.entries.begin(), boot_.entries.end(), [&](auto& e) { return e.first && !e.release.empty() && e.release == k.release; })) r.text[1] += "*";
            r.tone = k.running ? "\033[1;32m" : k.bootable ? "\033[32m" : r.text[1] == "not built" ? "\033[36m" : "\033[33m";
            rows_[Here].push_back(std::move(r));
        }
        settings_rows();
        for (size_t i = 0; i < patches_.size(); ++i) {
            auto& p = patches_[i];
            Row r;
            r.key = std::to_string(i + 1), r.text[0] = p.name, r.text[1] = p.on ? "on" : "off", r.text[2] = std::to_string(p.touches.size()), r.text[3] = p.package.substr(p.package.find('/') + 1);
            r.tone = p.on ? "\033[32m" : "\033[2m";
            rows_[Mine].push_back(std::move(r));
        }
        for (size_t i = 0; i < boot_.entries.size(); ++i) {
            auto& e = boot_.entries[i];
            Row r;
            r.key = std::to_string(i + 1), r.text[0] = e.title, r.text[1] = e.next ? "next time" : e.first ? "by default" : "";
            r.tone = e.next ? "\033[1;33m" : e.first ? "\033[1;32m" : "";
            rows_[Menu].push_back(std::move(r));
        }
        sched_ = scheduler_now();
        for (size_t i = 0; i < scheduler_modes().size(); ++i)
            if (sched_.mode == scheduler_modes()[i]) mode_ = i;
        for (auto& s : schedulers()) {
            Row r;
            r.key = r.text[0] = s, r.text[1] = s == sched_.name ? "running" : s == sched_.at_start ? "at start" : "", r.text[2] = scheduler_about(s);
            r.tone = s == sched_.name ? "\033[1;32m" : r.text[1].empty() ? "" : "\033[36m";
            rows_[Sched].push_back(std::move(r));
        }
        for (int v = 0; v < Views; ++v) cur_[size_t(v)] = std::clamp(cur_[size_t(v)], 0, std::max(0, int(rows_[size_t(v)].size()) - 1));
        offers_ready_ = false;
        if (view_ == Offers) go(Offers);
    }
    std::string value(const std::string& n) const {
        if (auto it = changed_.find(n); it != changed_.end()) return it->second;
        return set_.of(n);
    }
    void settings_rows() {
        rows_[Tuning].clear();
        auto add = [&](const std::string& n, const std::string& v, const std::string& about) {
            Row r;
            r.key = n, r.text[0] = n, r.text[1] = v.empty() ? "-" : v, r.text[2] = about;
            r.marked = changed_.contains(n), r.tone = v.empty() ? "\033[2m" : "\033[36m";
            rows_[Tuning].push_back(std::move(r));
        };
        for (auto& o : options()) add(o.name, value(o.name), o.about);
        std::map<std::string, std::string> raw;
        for (auto& r : set_.raw) raw[r.substr(0, r.find('='))] = r.substr(r.find('=') + 1);
        for (auto& [n, v] : changed_)
            if (n.starts_with("CONFIG_")) raw[n] = v;
        for (auto& [n, v] : raw) add(n, v, "your own");
    }
    void go(View v) {
        view_ = v;
        if (v != Offers || offers_ready_) return;
        Terminal::put("\033[H\033[7m" + fit(" One moment ...", 40) + "\033[0m");
        rows_[Offers].clear();
        Tree tree(*cfg_);
        for (auto& [cp, dist] : kernel_packages(*cfg_, tree)) {
            Row r;
            r.key = cp, r.text[0] = cp.substr(cp.find('/') + 1), r.text[3] = dist ? "finished" : "sources";
            for (Pkg* p : tree.versions(cp)) {
                if (p->ver.find("9999") != std::string::npos) continue;
                if (r.text[2].empty()) r.text[2] = p->ver;
                if (r.text[1].empty() && cfg_->is_visible(*p)) r.text[1] = p->ver;
            }
            r.tone = !inst_->versions(cp).empty() ? "\033[1;32m" : r.text[1].empty() ? "\033[33m" : "";
            if (r.text[1].empty()) r.text[1] = "-";
            rows_[Offers].push_back(std::move(r));
        }
        offers_ready_ = true;
        move(0);
    }

    // ---- doing something ---------------------------------------------------------------------
    void ask(const std::string& what, const std::string& prompt, const std::string& start = "") { asking_ = what, prompt_ = prompt, typed_ = start; }
    void set(const std::string& n, const std::string& v) {
        Settings s = set_;
        for (auto& [a, b] : changed_) s.set(a + "=" + b);
        if (auto wrong = s.set(n + "=" + v); !wrong.empty()) return void(message_ = wrong);
        std::string was = set_.of(n), now = s.of(n);
        if (n.starts_with("CONFIG_"))
            for (auto* x : {&set_, &s})
                for (auto& r : x->raw)
                    if (r.starts_with(n + "=")) (x == &s ? now : was) = r.substr(n.size() + 1);
        if (was == now) changed_.erase(n);
        else changed_[n] = now;
        if (auto r = s.remarks(); !r.empty()) message_ = r.back();
        settings_rows(), move(0);
    }
    void answer(Terminal& term, const std::string& what, const std::string& v) {
        if (what == "value") {
            size_t e = v.find('=');
            if (at() && !v.starts_with("CONFIG_")) set(at()->key, v);
            else if (e == std::string::npos) message_ = "CONFIG_NAME=y, m, n, a number or a text";
            else set(v.substr(0, e), v.substr(e + 1));
        } else if (what == "preset") {
            for (auto& p : presets())
                if (v == p.name) {
                    for (auto* x : p.settings) {
                        std::string s = x;
                        set(s.substr(0, s.find('=')), s.substr(s.find('=') + 1));
                    }
                    return void(message_ = "Preset " + v + ": s writes it");
                }
            message_ = "There is no preset \"" + v + "\"";
        } else if (what == "rename") {
            if (!words(v).empty()) call(term, {"rename", subject_, v});
        } else if (what == "patch") call(term, {"patches", "add", v});
        else if (what == "timeout") call(term, {"boot", "timeout", v});
        else if (what == "add" || what == "remove") {
            std::vector<std::string> c{"boot", "args", what};
            for (auto w : words(v)) c.emplace_back(w);
            call(term, c);
        } else if (what == "install") {
            std::vector<std::string> c{"install"};
            for (auto w : words(v)) c.emplace_back(w);
            call(term, c);
        }
    }
    void write_settings(Terminal& term) {
        if (changed_.empty()) return void(message_ = "Nothing was changed.");
        std::vector<std::string> c{"options"};
        for (auto& [n, v] : changed_) c.push_back(n + "=" + v);
        if (call(term, c)) changed_.clear(), settings_rows();
    }
    void act(Terminal& term, const std::string& k) {
        auto* r = at();
        std::vector<std::string> marked;
        for (auto& x : rows_[view_])
            if (x.marked) marked.push_back(x.key);
        if (k == "b" || k == "B") { // from everywhere
            if (!changed_.empty()) return void(message_ = "First write the changed settings: s");
            std::vector<std::string> c{"build"};
            if (view_ == Here && kernel()) c.push_back(kernel()->name());
            if (k == "B") c.push_back("--menu");
            call(term, c);
            return;
        }
        if (k == "u") return void(call(term, view_ == Offers && r ? std::vector<std::string>{"update", r->key} : view_ == Menu ? std::vector<std::string>{"boot", "update"} : std::vector<std::string>{"update"}));
        if (k == "s" && (view_ == Tuning || !changed_.empty())) return write_settings(term);
        switch (view_) {
        case Here:
            if (k == " " && r) r->marked = !r->marked, move(1);
            else if (k == "x" && r) {
                if (marked.empty()) marked.push_back(r->key);
                marked.insert(marked.begin(), "remove"), call(term, marked);
            } else if (k == "c") call(term, {"clean"});
            else if (k == "i" && r) call(term, {"initramfs", r->key});
            else if (k == "r" && r) ask("rename", "New name for " + r->key + ": "), subject_ = r->key;
            else if (k == "=") {
                if (marked.size() != 2) message_ = "Mark two of them with Space, then = shows how their settings differ.";
                else call(term, {"diff", marked[0], marked[1]}, false);
            } else if ((k == "d" || k == "n") && r) call(term, {"boot", k == "d" ? "default" : "next", r->key});
            else if (k == "h" && r && !boot_.hooks.empty()) call(term, {"boot", "hooks", r->key});
            break;
        case Offers:
            if (!r) break;
            if (k == "\r" || k == "i") call(term, {"install", r->key});
            else if (k == "t") call(term, {"install", r->key, "--testing"});
            else if (k == "v") ask("install", "Version and options: ", r->key + "-" + (r->text[2]));
            break;
        case Tuning: {
            if (k == "p") return ask("preset", "desktop, server or small: ");
            if (k == "+") return ask("value", "One of the kernel's own settings: ", "CONFIG_");
            if (!r) break;
            const Option* o = nullptr;
            for (auto& x : options())
                if (r->key == x.name) o = &x;
            if (k == "x") return set(r->key, "");
            if (!o || o->values.empty()) {
                if (k == "\r" || k == " " || k == "right") ask("value", r->key + (o ? ": " : "="), !o ? r->key + "=" + value(r->key) : value(r->key));
                break;
            }
            int n = int(o->values.size()), i = -1; // -1: not chosen
            for (int j = 0; j < n; ++j)
                if (value(r->key) == o->values[size_t(j)]) i = j;
            if (k == "\r" || k == " " || k == "right") i = i + 1 >= n ? -1 : i + 1;
            else if (k == "left") i = i < 0 ? n - 1 : i - 1;
            else break;
            set(r->key, i < 0 ? "" : o->values[size_t(i)]);
            break;
        }
        case Mine:
            if (k == "a") ask("patch", "File, address or known name: ");
            else if (k == "c") call(term, {"patches", "check"}, false);
            else if (r && (k == " " || k == "\r")) call(term, {"patches", r->text[1] == "on" ? "off" : "on", r->key});
            else if (r && k == "x") call(term, {"patches", "remove", r->key});
            break;
        case Menu:
            if (r && (k == "d" || k == "\r")) call(term, {"boot", "default", r->key});
            else if (r && k == "n") call(term, {"boot", "next", r->key});
            else if (k == "t") ask("timeout", "Seconds, or -1 to wait for a key: ", boot_.timeout);
            else if (k == "a") ask("add", "Arguments to add: ");
            else if (k == "r") ask("remove", "Arguments to remove: ");
            else if (k == "c") call(term, {"boot", "check"});
            break;
        case Sched:
            if (r && k == "\r") call(term, {"scheduler", r->key, scheduler_modes()[mode_]});
            else if (r && k == "o") call(term, {"scheduler", r->key, scheduler_modes()[mode_], "--once"});
            else if (k == "right" || k == "m") mode_ = (mode_ + 1) % scheduler_modes().size();
            else if (k == "left") mode_ = (mode_ + scheduler_modes().size() - 1) % scheduler_modes().size();
            else if (k == "x") call(term, {"scheduler", "off"});
            break;
        default: break;
        }
    }
    bool call(Terminal& term, std::vector<std::string> c, bool root = true) {
        c.insert(c.begin(), "kernel");
        if (!run_rp(term, c, root, message_)) return false;
        Terminal::put("\033[H\033[7m" + fit(" Reading ...", 40) + "\033[0m");
        load();
        return true;
    }

    // ---- drawing ------------------------------------------------------------------------------
    std::vector<std::string> details(int width) {
        std::vector<std::string> out;
        auto say = [&](sv s, const char* tone = "") {
            each_line(wrap(s, width, ""), [&](sv l) { out.push_back(*tone ? tone + fit(l, width) + "\033[0m" : std::string(l)); });
        };
        auto head = [&](const std::string& s) { out.push_back(""), out.push_back("\033[1m" + fit(s, width) + "\033[0m"); };
        auto* r = at();
        if (view_ == Here && kernel()) {
            auto& k = *kernel();
            say(k.name(), "\033[1m");
            say(k.package.empty() ? "No package owns it" : "From " + k.package);
            for (auto& m : remarks_)
                if (m.text.find(k.name()) != std::string::npos) say((m.bad ? "! " : "- ") + m.text, m.bad ? "\033[31m" : "\033[33m");
            if (!k.files.empty() || !k.modules.empty() || !k.tree.empty()) head("What belongs to it");
            auto line = [&](const std::string& p, uint64_t n) { out.push_back(fit(human(n), 9, true) + " " + p); };
            for (auto& f : k.files) line(f.path, f.size);
            if (!k.modules.empty()) line(k.modules, k.modules_size);
            if (!k.tree.empty()) line(k.tree, k.tree_size);
            if (!k.copies.empty()) head("The same kernel, under another name");
            for (auto& f : k.copies) line(f.path, f.size);
            auto c = read_kconfig(config_of(*cfg_, k));
            if (!c.empty()) {
                size_t before = out.size();
                head("How it was built");
                auto one = [&](const char* n, std::initializer_list<std::pair<const char*, const char*>> v) {
                    for (auto& [s, t] : v)
                        if (auto it = c.find(std::string("CONFIG_") + s); it != c.end() && it->second != "n") return void(out.push_back(fit(n, 14) + t));
                };
                one("compiler", {{"CC_IS_CLANG", "clang"}, {"CC_IS_GCC", "gcc"}});
                one("lto", {{"LTO_CLANG_FULL", "full"}, {"LTO_CLANG_THIN", "thin"}, {"LTO_NONE", "none"}});
                if (c.contains("CONFIG_HZ")) out.push_back(fit("hz", 14) + c["CONFIG_HZ"]);
                one("preempt", {{"PREEMPT_RT", "rt"}, {"PREEMPT_LAZY", "lazy"}, {"PREEMPT", "full"}, {"PREEMPT_VOLUNTARY", "voluntary"}, {"PREEMPT_NONE", "none"}});
                one("tick", {{"NO_HZ_FULL", "full"}, {"NO_HZ_IDLE", "idle"}, {"HZ_PERIODIC", "periodic"}});
                one("cpu", {{"X86_NATIVE_CPU", "native"}});
                one("sched-ext", {{"SCHED_CLASS_EXT", "yes"}});
                one("modules", {{"MODULE_COMPRESS_ZSTD", "zstd"}, {"MODULE_COMPRESS_XZ", "xz"}, {"MODULE_COMPRESS_GZIP", "gzip"}});
                if (out.size() == before + 2) out.resize(before);
            }
        } else if (view_ == Offers && r) {
            say(r->key, "\033[1m");
            Tree tree(*cfg_);
            auto& v = tree.versions(r->key);
            if (!v.empty()) say(v[0]->meta("DESCRIPTION"));
            say(r->text[3] == "finished" ? (r->key.ends_with("-bin") ? "Comes built: your settings and patches do not get into it." : "The package is a whole kernel; your settings and patches go into it when it is built.") : "Sources; the kernel is built from them with your settings and patches.");
            head("Versions");
            size_t n = 0;
            std::set<std::string> have;
            for (Pkg* p : inst_->versions(r->key)) have.insert(std::string(p->ver));
            for (Pkg* p : v)
                if (++n <= 14) out.push_back("  " + fit(p->ver, 20) + (have.contains(std::string(p->ver)) ? "\033[32minstalled\033[0m" : cfg_->is_visible(*p) ? "" : "\033[33mtesting or masked\033[0m"));
            if (n > 14) out.push_back("  and " + std::to_string(n - 14) + " older ones");
        } else if (view_ == Tuning) {
            if (r) {
                say(r->key, "\033[1m"), say(r->text[2]);
                for (auto& o : options())
                    if (r->key == o.name) {
                        std::string s;
                        for (auto* x : o.values) s += (s.empty() ? "" : ", ") + std::string(x);
                        if (!s.empty()) say("Can be " + s + "; - leaves it to the kernel's configuration.");
                        std::string v = value(o.name);
                        if (v.empty()) break;
                        head("In the kernel's words");
                        auto lines = config_lines(o.name, v);
                        for (auto& l : lines) out.push_back("  " + l);
                        if (lines.empty()) say("Nothing; it is about how the build goes.");
                    }
            }
            Settings s = set_;
            for (auto& [a, b] : changed_) s.set(a + "=" + b);
            if (auto v = s.remarks(); !v.empty()) {
                head("To think about");
                for (auto& x : v) say(x, "\033[33m");
            }
            if (!changed_.empty()) head("Not written yet"), say(std::to_string(changed_.size()) + " changed; s writes them. They count from the next build on.");
        } else if (view_ == Mine && r) {
            auto& p = patches_[size_t(std::atoi(r->key.c_str())) - 1];
            say(p.name, "\033[1m"), say(p.about), say("For " + p.package);
            head("Changes " + std::to_string(p.touches.size()) + (p.touches.size() == 1 ? " file" : " files"));
            for (size_t i = 0; i < p.touches.size() && i < 20; ++i) out.push_back("  " + p.touches[i]);
        } else if (view_ == Menu) {
            if (r) {
                auto& e = boot_.entries[size_t(std::atoi(r->key.c_str())) - 1];
                say(e.title, "\033[1m");
                if (!e.image.empty()) out.push_back(e.image);
                for (auto& i : e.initrd) out.push_back(i);
                if (!e.options.empty()) head("Arguments"), say(e.options);
            }
            if (boot_.kind != Boot::None) {
                head(boot_.kind == Boot::Grub ? "GRUB" : "systemd-boot");
                out.push_back(boot_.config);
                say("Waits " + (boot_.timeout.empty() ? "as long as is usual" : boot_.timeout == "-1" ? "until a key is pressed" : boot_.timeout + " s"));
            }
            head("Looked at");
            if (remarks_.empty()) say("Everything the menu starts is there, and every kernel has what it needs.", "\033[32m");
            for (auto& m : remarks_) say((m.bad ? "! " : "- ") + m.text, m.bad ? "\033[31m" : "\033[33m");
        } else if (view_ == Sched) {
            say(r ? r->key : "sched-ext", "\033[1m");
            if (r && !r->text[2].empty()) say(r->text[2]);
            if (sched_.can) {
                std::string m;
                for (size_t i = 0; i < scheduler_modes().size(); ++i) m += (i ? "  " : "") + (i == mode_ ? "\033[1;30;46m " + std::string(scheduler_modes()[i]) + " \033[0m" : "\033[2m" + std::string(scheduler_modes()[i]) + "\033[0m");
                head("Mode"), out.push_back(m), out.push_back("");
                out.push_back(fit("now", 14) + (sched_.name.empty() ? "the kernel's own" : sched_.name));
                out.push_back(fit("at the start", 14) + (sched_.at_start.empty() ? "the kernel's own" : sched_.at_start + ", " + (sched_.mode.empty() ? "auto" : sched_.mode)));
                out.push_back("");
            }
            say(sched_.can ? "Schedulers of programs, exchanged while the system runs. When one fails, the kernel's own takes over." : "The kernel that runs cannot do this. Build one with scx=yes.");
        }
        if (!r && view_ == Here) say("No kernels here. 2 shows which ones could be installed.");
        if (!r && view_ == Mine) say("No patches of your own. a adds one, from a file or an address.");
        if (!r && view_ == Menu && boot_.kind == Boot::None) {
            say("There is no boot menu here; another system may have it.");
            if (!boot_.hooks.empty()) head("Scripts that run for a new kernel");
            for (auto& h : boot_.hooks) out.push_back(h);
        }
        if (!r && view_ == Menu && boot_.closed) say("Only root can read the menu. Start this program with sudo to see it.", "\033[33m");
        return out;
    }
    std::string keys() const {
        switch (view_) {
        case Here: return "x:remove  b:build  B:with menu  u:update  d:default  n:once  i:initramfs  r:rename  c:clean  =:compare" + std::string(boot_.hooks.empty() ? "" : "  h:your scripts");
        case Offers: return "Enter:install  t:newest, testing too  v:a version  u:update";
        case Tuning: return "Enter, <, >:change  x:forget  p:preset  +:CONFIG_...  s:write  b:build";
        case Mine: return "a:add  Space:on, off  x:delete  c:do they fit  b:build";
        case Menu: return "d:default  n:once  t:timeout  a, r:arguments  u:write the menu  c:check";
        case Sched: return "Enter:use  o:until the next start  <, >:mode  x:the kernel's own";
        default: return "";
        }
    }
    void draw() {
        struct winsize w = {};
        if (ioctl(1, TIOCGWINSZ, &w) || !w.ws_col) w.ws_col = 80, w.ws_row = 24;
        int cols = std::max<int>(40, w.ws_col), high = std::max<int>(8, w.ws_row);
        page_ = high - 5;
        auto& rows = rows_[view_];
        int &cur = cur_[view_], &top = top_[view_];
        if (cur < top) top = cur;
        if (cur >= top + page_) top = cur - page_ + 1;
        top = std::clamp(top, 0, std::max(0, int(rows.size()) - page_));
        bool side = cols >= 96;
        int left = side ? cols - std::min(64, cols * 9 / 20) - 3 : cols, right = cols - left - 3;
        std::string o = "\033[H", tabs;
        for (int v = 0; v < Views; ++v) {
            std::string t = " " + std::to_string(v + 1) + (cols >= 90 || v == view_ ? std::string(" ") + view_names[v] : "") + " ";
            tabs += (v == view_ ? "\033[1;30;46m" : "\033[2m") + t + "\033[0m ";
        }
        o += tabs + "\033[K\r\n";
        // The widths: what is fixed first, the rest for the one without a width.
        auto& cs = columns[view_];
        int width[4] = {}, rest = left - 2, n = 0;
        for (int i = 0; i < 4; ++i)
            if (cs[size_t(i)].width && (left >= 60 || i < 2)) width[i] = cs[size_t(i)].width, rest -= width[i] + 1;
        for (int i = 0; i < 4; ++i)
            if (!cs[size_t(i)].width && !n && *cs[size_t(i)].name) width[i] = std::max(8, rest - 1), n = 1;
        std::string h = "  ";
        for (int i = 0; i < 4; ++i)
            if (width[i]) h += fit(cs[size_t(i)].name, width[i], cs[size_t(i)].right) + " ";
        o += "\033[2m" + fit(h, left) + "\033[0m" + (side ? " \033[2m│\033[0m" : "") + "\033[K\r\n";
        auto info = side || rows.empty() ? details(side ? right : cols - 2) : std::vector<std::string>{};
        if (help_) info = {"\033[1mKeys\033[0m", "", "Tab, 1-6    the pages", "up, down    also j and k, PgUp, PgDn, g, G", "Space       mark, or switch", "Enter       the usual thing", "b, B        build; B opens the kernel's own menu first",
                           "u           update to the newest version", "s           write changed settings", "", "On this page:", "", "q           end", "", "Everything is done by \"alm kernel\",", "which shows its plan and asks."};
        const std::string all_keys = keys();
        if (help_) {
            int n = 11;
            for (sv s = all_keys; !s.empty();) {
                size_t e = s.find("  "), colon = s.find(':');
                info.insert(info.begin() + n++, "  " + fit(s.substr(0, colon), 12) + std::string(s.substr(colon + 1, e == sv::npos ? e : e - colon - 1)));
                if (e == sv::npos) break;
                s.remove_prefix(e + 2);
            }
        }
        bool over = !side && (help_ || rows.empty()); // no room beside the list
        for (int y = 0; y < page_; ++y) {
            size_t i = size_t(top + y);
            std::string l(size_t(left), ' ');
            if (i < rows.size()) {
                auto& r = rows[i];
                std::string on = int(i) == cur ? "\033[7m" : "";
                l = on + (r.marked ? "\033[1;31m*\033[0m" + on + " " : "  ");
                int len = 2;
                for (int c = 0; c < 4; ++c)
                    if (width[c]) l += (c <= 1 ? r.tone : "") + fit(r.text[c], width[c], cs[size_t(c)].right) + "\033[0m" + on + " ", len += width[c] + 1;
                l += std::string(size_t(std::max(0, left - len)), ' ');
            }
            std::string d = y < int(info.size()) ? info[size_t(y)] : "";
            if (over) l = " " + (d.find('\033') != std::string::npos ? d : fit(d, cols - 1));
            if (side) l += "\033[0m \033[2m│\033[0m " + (d.find('\033') != std::string::npos ? d : fit(d, right));
            o += l + "\033[0m\033[K\r\n";
        }
        int bad = 0;
        for (auto& r : remarks_) bad += r.bad;
        static const char* const things[] = {"kernel", "package", "setting", "patch", "entry", "scheduler"};
        std::string t = " " + std::to_string(rows.size()) + " " + things[view_], many = view_ == Mine ? "patches" : view_ == Menu ? "entries" : std::string(things[view_]) + "s";
        if (rows.size() != 1) t = " " + std::to_string(rows.size()) + " " + many;
        if (view_ == Here) {
            uint64_t sum = 0, marked = 0;
            int m = 0;
            for (auto& k : kernels_) sum += k.size();
            for (size_t i = 0; i < rows.size(); ++i)
                if (rows[i].marked) marked += kernels_[i].size(), ++m;
            t += ", " + human(sum) + (m ? "   marked: " + std::to_string(m) + ", " + human(marked) : "") + (bad ? "   " + std::to_string(bad) + " to look at, see 5" : "");
        }
        if (!changed_.empty()) t += "   changed, not written: " + std::to_string(changed_.size()) + " (s)";
        if (!message_.empty()) t = " " + message_;
        o += "\033[7m" + fit(t, cols) + "\033[0m\r\n";
        if (!asking_.empty()) {
            std::string s = " " + prompt_ + typed_ + "_";
            int len = 0;
            for (char c : s) len += (c & 0xc0) != 0x80;
            while (len > cols && !s.empty()) { // the end is what one types at
                size_t e = 1;
                while (e < s.size() && (s[e] & 0xc0) == 0x80) ++e;
                s.erase(0, e), --len;
            }
            o += fit(s, cols);
        } else o += "\033[2m" + fit(" ?:keys  q:end  " + all_keys, cols) + "\033[0m";
        o += "\033[J";
        Terminal::put(o);
    }
};
} // namespace

int main(int argc, char** argv) {
    std::string me = base_name(argv[0]);
    if (argc > 1) {
        bool help = std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h";
        std::fprintf(help ? stdout : stderr, "HUSK, Handles, Updates and Settles Kernels: their settings and patches, and the boot menu, on one screen. ? shows the keys.\nIt has no options; \"alm kernel\" does the same from the command line.\n");
        return help ? 0 : 2;
    }
    if (!isatty(0) || !isatty(1)) return std::fprintf(stderr, "%s needs a terminal\n", me.c_str()), 2;
    prepare_signals();
    try {
        return Desk().run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", me.c_str(), e.what());
        return 2;
    }
}
