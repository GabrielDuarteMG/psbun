// PS5Term - owned SSH command-channel adapter. GPL-3.0-or-later.
#pragma once
#include "../builtin_shell.hpp"
#include "../platform/program_runner.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
namespace term::ssh
{
enum class SessionMode
{
    shell,
    exec
};
// Transport independent. One owner calls all methods; no threads or sockets.
// No PTY, resize of a running program, forwarding or child processes of its own;
// PS5 programs (`run`, `bun`) run through platform::ProgramRunner.
class CommandSession
{
  public:
    // terminal: the client sent pty-req (its terminal is raw: Enter is CR, Ctrl+C is
    // byte 0x03, it does not echo).
    CommandSession(SessionMode, std::string_view command = {},
                   std::string_view directory = "/data", bool terminal = false) noexcept;
    CommandSession(const CommandSession &) = delete;
    CommandSession &operator=(const CommandSession &) = delete;
    // Returns the consumed prefix; a transport must retain and retry the tail.
    std::size_t write(std::string_view) noexcept;
    void finish_input() noexcept
    {
        eof_ = true;
    }
    // A transport's signal request. An exec channel's stdin is data, so a 0x03
    // byte there must never be mistaken for this.
    void interrupt() noexcept
    {
        if (!ending_)
            interrupt_ = true;
    }
    void tick() noexcept;
    std::size_t read_stdout(char *, std::size_t) noexcept;
    std::size_t read_stderr(char *, std::size_t) noexcept;
    bool finished() const noexcept;
    int exit_status() const noexcept
    {
        return status_;
    }
    void close() noexcept;
    // The size of the client's terminal for the next program's COLUMNS/LINES; a running
    // program cannot be resized. Zero keeps the previous value.
    void resize(unsigned columns, unsigned rows) noexcept
    {
        if (columns)
            columns_ = columns;
        if (rows)
            rows_ = rows;
    }
    void configure_programs(platform::ProgramRunner::Config config) noexcept // tests
    {
        runner_.configure(config);
    }
    void configure_bun(const char *app_root, const char *target) noexcept // tests
    {
        shell_.configure_bun(app_root, target);
    }

  private:
    template <std::size_t Capacity> struct Queue
    {
        std::array<char, Capacity> bytes{};
        std::size_t head = 0, size = 0;
        std::size_t space() const noexcept
        {
            return Capacity - size;
        }
        void push(std::string_view) noexcept;
        std::size_t read(char *, std::size_t) noexcept;
        void clear() noexcept
        {
            head = 0;
            size = 0;
        }
    };
    SessionMode mode_;
    BuiltinShell shell_;
    Queue<4096> input_{};
    Queue<8192> output_{};
    Queue<1024> errors_{};
    std::array<char, 513> line_{};
    std::size_t length_ = 0;
    bool running_ = false, eof_ = false, ending_ = false, overflow_ = false, invalid_ = false;
    bool cr_ = false, interrupt_ = false;
    unsigned escape_ = 0;
    int status_ = 0;
    int completion_override_ = -1;
    void submit_line() noexcept;
    enum class Edit
    {
        more,
        line,
        eof
    };
    platform::ProgramRunner runner_;
    bool terminal_ = false, program_active_ = false, alternate_ = false, csi_alt_ = false;
    unsigned columns_ = 80, rows_ = 24;
    std::array<char, 4096> to_program_{};
    std::size_t to_program_size_ = 0;
    std::uint64_t program_ended_at_ = 0;
    unsigned csi_ = 0, csi_number_ = 0;
    Edit edit(char) noexcept;
    void start_program() noexcept;
    void tick_program() noexcept;
    void feed_program() noexcept;
    void watch_screen(std::string_view) noexcept;
    void end_program() noexcept;
    void reset_line() noexcept;
};
} // namespace term::ssh
