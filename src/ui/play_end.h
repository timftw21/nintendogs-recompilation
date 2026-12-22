#pragma once
// What the player is told when the game has ended by itself, or has not done on its way out what it was asked to do (play_app.cpp shows it in one box). Pure text, for the self-tests.

#include <format>
#include <string>

namespace ndogs {

struct PlayEnd {
    std::string error{};                    // why the game ended by itself; empty when the player closed it
    bool started = false;                   // the game was running by then
    std::string save_file{}, save_error{};  // the last save could not be written, and why
    std::string save_kept_as{};             // the copy of it that was left beside the save
    bool import = false, restart = false;   // what the player asked for (an import restarts the game)
    std::string import_error{};             // the import was tried and failed: the game goes on with the save it had
};

// Empty when there is nothing to tell.
inline std::string play_end_text(const PlayEnd& e) {
    std::string text;
    auto add = [&](const std::string& paragraph) { text += (text.empty() ? "" : "\n\n") + paragraph; };
    const bool failed = !e.error.empty() || !e.save_error.empty();
    if (!e.error.empty()) add(std::format("The game {}: {}", e.started ? "had to close" : "could not start", e.error));
    if (!e.save_error.empty()) add(std::format("The game's last save could not be written to {}: {}\nThe file still holds the save before it.{}", e.save_file, e.save_error,
                                               e.save_kept_as.empty() ? "" : std::format("\nThe last save is in {}: import it in the settings (F1) when the file can be written again.", e.save_kept_as)));
    if (!e.import_error.empty()) add(std::format("The save was not imported: {}\nThe game starts again with the save it had.", e.import_error));
    else if (failed && e.import) add("The save you chose was not imported.");
    else if (failed && e.restart) add("The game was not started again.");
    return text;
}

}  // namespace ndogs
