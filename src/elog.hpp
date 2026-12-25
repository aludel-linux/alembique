#pragma once
#include "build.hpp"

#include <mutex>

namespace rp {
// What ebuilds had to say goes where PORTAGE_ELOG_SYSTEM wants it: echo, save, save_summary, mail, mail_summary, custom, syslog.
class Elog {
public:
    explicit Elog(const Context& c, std::string root = {});
    ~Elog() { finish(); }
    // Saves, mails or hands it on at once, so that nothing is lost when a long run is cut short.
    void add(const std::string& cpv, const std::vector<Message>& lines);
    void finish(); // what comes at the end: echo, one mail about everything, and waiting for the commands

private:
    struct Note {
        std::string cpv, text;
        std::vector<Message> lines;
    };
    const Context& ctx_;
    std::string root_;
    std::vector<std::pair<std::string, std::vector<std::string>>> systems_; // with their classes
    std::vector<Note> echo_, mail_;
    std::vector<pid_t> commands_;
    std::mutex lock_;
    std::string save(const std::string& cpv, const std::string& text);
    void mail(const std::string& subject, const std::string& body, const std::vector<std::string>& parts);
};
} // namespace rp
