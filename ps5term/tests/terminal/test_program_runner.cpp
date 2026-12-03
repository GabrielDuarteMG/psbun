// PS5Term GPL-3.0-or-later. `run` end to end on the host: the PS5 shell asks, the tab's
// connection writes the request and sends the launcher to a fake ELF loader, and a fake
// launcher (using the payload's own request parser) connects back and plays a program.
#include "fake_run_loader.hpp"
#include "ssh/command_session.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <utility>

namespace
{
struct Tab
{
    term::TerminalModel model{24, 80};
    term::Connection connection{no_pty()};
    std::uint64_t now = 1000000;
    void tick(int times = 1)
    {
        for (int i = 0; i < times; ++i)
        {
            connection.tick(model, now += 10000);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    bool wait_for(std::string_view text, int limit = 2000)
    {
        for (int i = 0; i < limit; ++i)
        {
            tick();
            if (screen_has(model, text))
                return true;
        }
        std::fprintf(stderr, "waiting for [%.*s]; the screen shows:\n",
                     static_cast<int>(text.size()), text.data());
        for (int r = 0; r < model.rows(); ++r)
        {
            std::string line;
            for (int c = 0; c < model.columns(); ++c)
            {
                const auto cp = model.cell(r, c).codepoints[0];
                line += cp >= 0x20 && cp <= 0x7e ? static_cast<char>(cp) : ' ';
            }
            if (line.find_first_not_of(' ') != std::string::npos)
                std::fprintf(stderr, "  |%s\n", line.c_str());
        }
        return false;
    }
};
void write_file(const std::string &path, std::string_view bytes)
{
    FILE *file = std::fopen(path.c_str(), "wb");
    assert(file);
    std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
}
std::string shell_errors(term::BuiltinShell &shell)
{
    std::string errors;
    char out[256];
    for (int i = 0; i < 50; ++i)
    {
        shell.tick();
        errors.append(out, shell.read_error(out, sizeof out));
    }
    return errors;
}
// Ticks an SSH session until its stdout shows text.
bool session_wait(term::ssh::CommandSession &session, std::string &out, std::string &err,
                  std::string_view text, int limit = 2000)
{
    char bytes[4096];
    for (int i = 0; i < limit; ++i)
    {
        session.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        out.append(bytes, session.read_stdout(bytes, sizeof bytes));
        err.append(bytes, session.read_stderr(bytes, sizeof bytes));
        if (out.find(text) != std::string::npos)
            return true;
    }
    std::fprintf(stderr, "waiting for [%.*s]; stdout: [%s] stderr: [%s]\n",
                 static_cast<int>(text.size()), text.data(), out.c_str(), err.c_str());
    return false;
}
} // namespace

int main()
{
    char directory[] = "/tmp/ps5term-run-XXXXXX";
    assert(mkdtemp(directory));
    const std::string launcher = std::string(directory) + "/ps5term-run.elf",
                      request = std::string(directory) + "/run/request",
                      terminfo = std::string(directory) + "/terminfo";
    FILE *file = std::fopen(launcher.c_str(), "wb");
    std::fwrite(launcher_bytes.data(), 1, launcher_bytes.size(), file);
    std::fclose(file);

    for (const bool interrupt : {true, false})
    {
        FakeLoader loader;
        loader.request_path = request;
        loader.start(interrupt);
        Tab tab;
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_source = launcher.c_str(); // any file stands in for the entry
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = loader.port;
        config.connect_timeout_ms = 5000;
        tab.connection.configure_programs(config);
        tab.tick(5);
        assert(tab.connection.submit("cd /tmp"));
        tab.tick(5);
        assert(tab.connection.submit(("run " + launcher + " \"two words\" x \"\"").c_str()));
        assert(tab.wait_for("name?"));
        assert(tab.connection.running_program() && !tab.connection.native());
        assert(loader.received_arguments == launcher + "|two words|x||"); // the empty last one too
        assert(access((terminfo + "/x/xterm-256color").c_str(), R_OK) == 0);
        // Another user (the payload) must read both; seen on the console with 0600.
        struct stat info
        {
        };
        assert(stat((terminfo + "/x/xterm-256color").c_str(), &info) == 0 &&
               (info.st_mode & 0777) == 0644);
        assert(stat((std::string(directory) + "/run").c_str(), &info) == 0 &&
               (info.st_mode & 0711) == 0711);
        // Cooked: the app's line editor sends a whole line.
        assert(tab.connection.submit("Ada"));
        assert(tab.wait_for("FULL SCREEN"));
        assert(screen_has(tab.model, "hi Ada") || tab.model.alternate_screen());
        tab.tick(3);
        assert(tab.connection.native());             // Full screen: keys go straight through.
        assert(tab.connection.write_raw("a\rb", 3)); // Enter arrives as LF
        if (interrupt)
        {
            assert(tab.wait_for("keys=a"));
            assert(tab.connection.write_raw("\x03", 1)); // Ctrl+C: SIGINT, not a key
            assert(tab.wait_for("[ps5term-run.elf stopped by signal 2]"));
            assert(loader.got_interrupt);
        }
        else
            assert(tab.wait_for("[ps5term-run.elf exited with status 5]"));
        // The PS5 shell is back, on the normal screen, with its prompt.
        assert(!tab.connection.running_program() && !tab.model.alternate_screen());
        assert(tab.connection.submit("echo back"));
        assert(tab.wait_for("back"));
        loader.thread.join();
    }
    // `bun`: Bun is copied out of the app first, then runs as `run` would, with the copy's
    // bun.elf ahead of the typed arguments.
    const std::string bun_app = std::string(directory) + "/app-bun",
                      bun_target = std::string(directory) + "/data/ps5term/bun",
                      bun_elf = bun_target + "/bin/bun.elf";
    assert(mkdir(bun_app.c_str(), 0755) == 0 && mkdir((bun_app + "/bin").c_str(), 0755) == 0);
    write_file(bun_app + "/version", "bun-test-1\n");
    write_file(bun_app + "/bin/bun.elf", "\177ELF fake bun");
    for (const auto &[command, expected] :
         {std::pair<std::string, std::string>{"bun --version", bun_elf + "|--version|"},
          {"bun -e x", bun_elf + "|-e|x|"}})
    {
        FakeLoader loader;
        loader.request_path = request;
        loader.start(false);
        Tab tab;
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = loader.port;
        config.connect_timeout_ms = 5000;
        tab.connection.configure_programs(config);
        tab.connection.configure_bun(bun_app.c_str(), bun_target.c_str());
        tab.tick(5);
        assert(tab.connection.submit("cd /tmp"));
        tab.tick(5);
        assert(tab.connection.submit(command.c_str()));
        assert(tab.wait_for("name?"));
        assert(loader.received_arguments == expected);
        assert(access(bun_elf.c_str(), R_OK) == 0);
        assert(tab.connection.submit("Ada"));
        assert(tab.wait_for("FULL SCREEN"));
        tab.tick(3);
        assert(tab.connection.write_raw("a\rb", 3));
        assert(tab.wait_for("[bun.elf exited with status 5]"));
        loader.thread.join();
    }
    // SSH exec without a PTY: `ssh ps5 bun --version`. Stdin sent before the launch waits
    // for the program; the output is exactly the program's and its status is the channel's.
    {
        FakeLoader loader;
        loader.request_path = request;
        loader.start(false);
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = loader.port;
        config.connect_timeout_ms = 5000;
        term::ssh::CommandSession e(term::ssh::SessionMode::exec, "bun --version", "/tmp");
        e.configure_programs(config);
        e.configure_bun(bun_app.c_str(), bun_target.c_str());
        assert(e.write("Ada\na\nb") == 7);
        std::string out, err;
        char bytes[4096];
        for (int i = 0; i < 3000 && !e.finished(); ++i)
        {
            e.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            out.append(bytes, e.read_stdout(bytes, sizeof bytes));
            err.append(bytes, e.read_stderr(bytes, sizeof bytes));
        }
        assert(e.finished());
        assert(loader.received_arguments == bun_elf + "|--version|");
        assert(out.find("name? hi Ada\n") != std::string::npos);
        assert(out.find("\033[?1049h") != std::string::npos);
        assert(out.find(" keys=a\nb") != std::string::npos);
        assert(out.find("exited with status") == std::string::npos);
        assert(err.empty() && e.exit_status() == 5);
        loader.thread.join();
    }
    // Nothing to copy: the shell says why, with status 1, and starts nothing. (Not
    // interactive, so the message stays on the error stream.)
    {
        term::BuiltinShell shell("/tmp", false);
        const std::string missing = std::string(directory) + "/no-app-bun";
        shell.configure_bun(missing.c_str(), bun_target.c_str());
        assert(shell.submit("bun"));
        const auto errors = shell_errors(shell);
        assert(errors ==
               "bun: could not install Bun to " + bun_target + ": No such file or directory\n");
        assert(shell.exit_status() == 1 && !shell.program_requested());
    }
    // Package commands get `--backend=copyfile` right after the subcommand (no hard links
    // on /data); an explicit backend and other subcommands are left alone.
    for (const auto &[command, expected] :
         {std::pair<std::string, std::string>{"bun install -g omp",
                                              "install|--backend=copyfile|-g|omp|"},
          {"bun add -g omp --backend=hardlink", "add|-g|omp|--backend=hardlink|"},
          {"bun run install", "run|install|"}})
    {
        term::BuiltinShell shell("/tmp", false);
        shell.configure_bun(bun_app.c_str(), bun_target.c_str());
        assert(shell.submit(command.c_str()));
        for (int i = 0; i < 100 && !shell.program_requested(); ++i)
            shell.tick();
        assert(shell.program_requested());
        std::string actual(shell.program_arguments());
        std::replace(actual.begin(), actual.end(), '\0', '|');
        assert(actual == bun_elf + "|" + expected);
    }

    // `bunx PACKAGE` runs `bun x`. A bin in user-bin/ runs its shim's target in bun.elf
    // (installed by the cases above); a name with a slash, a foreign script and a missing
    // name are unknown commands.
    write_file(bun_target + "/user-bin/semver",
               "#!/usr/bin/env bun\n// bun-ps5-bin-shim ../install/global/node_modules/semver/bin/semver.js\n"
               "require(require(\"path\").resolve(__dirname, \"../install/global/node_modules/semver/bin/semver.js\"));\n");
    write_file(bun_target + "/user-bin/abs",
               "#!/usr/bin/env bun\n// bun-ps5-bin-shim /data/x/cli.js\n"
               "require(require(\"path\").resolve(__dirname, \"/data/x/cli.js\"));\n");
    write_file(bun_target + "/user-bin/foreign", "#!/bin/sh\necho hi\n");
    for (const auto &[command, expected] :
         {std::pair<std::string, std::string>{"bunx cowsay hi", bun_elf + "|x|cowsay|hi|"},
          {"semver x", bun_elf + "|" + bun_target +
                           "/user-bin/../install/global/node_modules/semver/bin/semver.js|x|"},
          {"abs", bun_elf + "|/data/x/cli.js|"}})
    {
        term::BuiltinShell shell("/tmp", false);
        shell.configure_bun(bun_app.c_str(), bun_target.c_str());
        assert(shell.submit(command.c_str()));
        for (int i = 0; i < 100 && !shell.program_requested(); ++i)
            shell.tick();
        assert(shell.program_requested());
        std::string actual(shell.program_arguments());
        std::replace(actual.begin(), actual.end(), '\0', '|');
        assert(actual == expected);
    }
    for (const char *command : {"foreign", "nobin", "user-bin/semver"})
    {
        term::BuiltinShell shell("/tmp", false);
        shell.configure_bun(bun_app.c_str(), bun_target.c_str());
        assert(shell.submit(command));
        assert(shell_errors(shell).find("Unknown command") != std::string::npos);
        assert(shell.exit_status() == 127 && !shell.program_requested());
    }
    // Nothing to copy: `bunx` says why, as `bun` does.
    {
        term::BuiltinShell shell("/tmp", false);
        const std::string missing = std::string(directory) + "/no-app-bun";
        shell.configure_bun(missing.c_str(), bun_target.c_str());
        assert(shell.submit("bunx cowsay"));
        assert(shell_errors(shell) == "bunx: could not install Bun to " + bun_target +
                                          ": No such file or directory\n");
        assert(shell.exit_status() == 1 && !shell.program_requested());
    }
    // No loader on the port: a clear message, and the shell carries on.
    {
        unsigned closed_port = 0;
        close(listen_any(closed_port));
        Tab tab;
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = closed_port;
        config.connect_timeout_ms = 500;
        tab.connection.configure_programs(config);
        tab.tick(5);
        assert(tab.connection.submit(("run " + launcher).c_str()));
        assert(tab.wait_for("no ELF loader on port 9021"));
        assert(!tab.connection.running_program());
        assert(tab.connection.submit("echo still here"));
        assert(tab.wait_for("still here"));
    }
    // A loader that takes the launcher but never runs it: Ctrl+C gives the tab back at once,
    // and meanwhile a second tab is told to wait instead of overwriting the first's request.
    {
        unsigned port = 0;
        const int silent = listen_any(port);
        Tab tab, other;
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = port;
        config.connect_timeout_ms = 60000;
        tab.connection.configure_programs(config);
        other.connection.configure_programs(config);
        tab.tick(5);
        other.tick(5);
        assert(tab.connection.submit(("run " + launcher).c_str()));
        tab.tick(20);
        assert(tab.connection.running_program());
        assert(other.connection.submit(("run " + launcher).c_str()));
        assert(other.wait_for("another tab is starting a program"));
        assert(tab.connection.interrupt());
        assert(tab.wait_for("run: cancelled"));
        assert(!tab.connection.running_program());
        assert(tab.connection.submit("echo free again"));
        assert(tab.wait_for("free again"));
        close(silent);
        unlink(request.c_str());
    }
    // Missing program: the shell says so without trying.
    {
        Tab tab;
        tab.tick(5);
        assert(tab.connection.submit("run /tmp/does-not-exist-ps5term"));
        assert(tab.wait_for("No such file"));
        assert(!tab.connection.running_program());
    }
    // SSH shell with a PTY: the session echoes and sends lines, then raw keys once the
    // program goes full screen; Ctrl+C is SIGINT; the shell prompt returns.
    {
        FakeLoader loader;
        loader.request_path = request;
        loader.start(true);
        term::platform::ProgramRunner::Config config;
        config.request_path = request.c_str();
        config.launcher_path = launcher.c_str();
        config.terminfo_source = launcher.c_str();
        config.terminfo_directory = terminfo.c_str();
        config.loader_port = loader.port;
        config.connect_timeout_ms = 5000;
        term::ssh::CommandSession s(term::ssh::SessionMode::shell, {}, "/tmp", true);
        s.configure_programs(config);
        std::string out, err;
        assert(session_wait(s, out, err, "/tmp$ "));
        assert(s.write("run " + launcher + "\r") == launcher.size() + 5);
        assert(session_wait(s, out, err, "name?"));
        assert(s.write("Ada\r") == 4);
        assert(session_wait(s, out, err, "hi Ada"));
        assert(out.find("Ada\r\n") != std::string::npos); // local echo
        assert(session_wait(s, out, err, "FULL SCREEN"));
        assert(s.write("a\rb") == 3);
        assert(session_wait(s, out, err, " keys=a\nb"));
        assert(s.write("\x03") == 1);
        assert(session_wait(s, out, err, "[ps5term-run.elf stopped by signal 2]"));
        assert(loader.got_interrupt);
        assert(out.find("\033[?1049l") != std::string::npos);
        assert(s.write("echo back\r") == 10);
        assert(session_wait(s, out, err, "back\n/tmp$ "));
        loader.thread.join();
    }
    std::filesystem::remove_all(bun_app);
    std::filesystem::remove_all(std::string(directory) + "/data");
    unlink(launcher.c_str());
    unlink((terminfo + "/x/xterm-256color").c_str());
    rmdir((terminfo + "/x").c_str());
    rmdir(terminfo.c_str());
    rmdir((std::string(directory) + "/run").c_str());
    rmdir(directory);
    std::puts("PASS: run: request, loader, launcher token, line and raw input, Ctrl+C as SIGINT, "
              "exit status, missing loader and program, SSH shell and exec; bun: install, "
              "arguments, install failure");
}
