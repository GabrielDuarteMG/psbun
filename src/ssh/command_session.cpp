// PS5Term - GPL-3.0-or-later.
#include "command_session.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
namespace term::ssh
{
namespace
{
std::uint64_t now_ms() noexcept
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000 +
           static_cast<std::uint64_t>(now.tv_nsec) / 1000000;
}
} // namespace
template <std::size_t Capacity>
void CommandSession::Queue<Capacity>::push(std::string_view value) noexcept
{
    // A caller must reserve the whole write. Keep this invariant enforced on
    // PS5 too, whose minimal runtime does not export the libc assert helper.
    if (value.size() > space())
        __builtin_trap();
    for (char c : value)
    {
        bytes[(head + size) % Capacity] = c;
        ++size;
    }
}
template <std::size_t Capacity>
std::size_t CommandSession::Queue<Capacity>::read(char *destination, std::size_t capacity) noexcept
{
    if (!destination)
        return 0;
    const auto count = std::min(size, capacity);
    for (std::size_t i = 0; i < count; ++i)
    {
        destination[i] = bytes[head];
        bytes[head] = 0;
        head = (head + 1) % Capacity;
    }
    size -= count;
    return count;
}
CommandSession::CommandSession(SessionMode mode, std::string_view command,
                               std::string_view directory, bool terminal) noexcept
    : mode_(mode), shell_(directory, mode == SessionMode::shell), terminal_(terminal)
{
    running_ = shell_.submit(mode == SessionMode::exec ? command : std::string_view{});
    if (!running_)
    {
        errors_.push("Invalid or overlong command.\n");
        status_ = 2;
        ending_ = true;
    }
}
std::size_t CommandSession::write(std::string_view bytes) noexcept
{
    if (ending_)
        return 0;
    // Ctrl-C must work while a command runs, the queue is full, or after stdin EOF. An
    // exec channel without a PTY carries data, where 0x03 is just a byte.
    std::size_t consumed = 0;
    if (mode_ == SessionMode::shell || terminal_)
    {
        if (const auto last = bytes.rfind('\x03'); last != bytes.npos)
        {
            input_.clear();
            interrupt_ = true;
            eof_ = false;
            consumed = last + 1;
            bytes.remove_prefix(consumed);
        }
    }
    if (eof_ && !program_active_)
        return consumed + bytes.size();
    // Exec stdin is kept too: a program started by the command reads it once it runs.
    const auto count = std::min(bytes.size(), input_.space());
    input_.push(bytes.substr(0, count));
    return consumed + count;
}
void CommandSession::reset_line() noexcept
{
    line_ = {};
    length_ = 0;
    overflow_ = false;
    invalid_ = false;
}
void CommandSession::submit_line() noexcept
{
    output_.push("\r\n");
    if (overflow_ || invalid_)
    {
        errors_.push(overflow_ ? "Command too long; nothing executed.\n"
                               : "Invalid command bytes; nothing executed.\n");
        completion_override_ = 2;
        running_ = shell_.submit("");
    }
    else
    {
        const std::string_view line(line_.data(), length_);
        std::string_view word = line;
        while (word.starts_with(' ') || word.starts_with('\t'))
            word.remove_prefix(1);
        while (word.ends_with(' ') || word.ends_with('\t'))
            word.remove_suffix(1);
        if (word == "exit" || word.starts_with("exit ") || word.starts_with("exit\t"))
        {
            // Plain exit reports the last command's status, like a POSIX shell.
            word.remove_prefix(4);
            while (word.starts_with(' ') || word.starts_with('\t'))
                word.remove_prefix(1);
            int code = 0;
            bool valid = !word.empty();
            for (char ch : word)
            {
                valid = valid && ch >= '0' && ch <= '9';
                if (valid && code < 1000)
                    code = code * 10 + (ch - '0');
            }
            if (valid)
                status_ = code & 255;
            else if (!word.empty())
                status_ = 2;
            eof_ = true;
            ending_ = true;
            input_.clear();
        }
        else
            running_ = shell_.submit(line);
    }
    reset_line();
}
CommandSession::Edit CommandSession::edit(char c) noexcept
{
    if (cr_ && c == '\n')
    {
        cr_ = false;
        return Edit::more;
    }
    cr_ = false;
    if (escape_)
    {
        // Drop bounded ANSI cursor-key sequences rather than injecting
        // their suffix into the line. No history/PTY emulation here.
        // A line ending always ends the sequence: an unfinished escape must
        // not join two lines into one.
        if (c == '\r' || c == '\n')
            escape_ = 0;
        else
        {
            if (escape_ == 1 && (c == '[' || c == 'O'))
                escape_ = 2;
            else if (escape_ == 1 || (c >= '@' && c <= '~') || ++escape_ > 32)
                escape_ = 0;
            return Edit::more;
        }
    }
    if (c == 27)
    {
        escape_ = 1;
        return Edit::more;
    }
    if (c == '\r' || c == '\n')
    {
        cr_ = c == '\r';
        return Edit::line;
    }
    if (c == 4)
        return length_ || overflow_ || invalid_ ? Edit::line : Edit::eof;
    if (c == 8 || c == 127)
    {
        if (length_ && !overflow_)
        {
            // Remove a whole UTF-8 character, never half of one.
            while (length_ > 1 && (static_cast<unsigned char>(line_[length_ - 1]) & 0xc0) == 0x80)
                line_[--length_] = 0;
            line_[--length_] = 0;
            output_.push("\b \b");
        }
        return Edit::more;
    }
    if (c == 0)
    {
        invalid_ = true;
        return Edit::more;
    }
    if (static_cast<unsigned char>(c) < 32 && c != '\t')
        return Edit::more;
    if (length_ == 512)
        overflow_ = true;
    if (!overflow_)
        line_[length_++] = c;
    output_.push({&c, 1});
    return Edit::more;
}
void CommandSession::tick() noexcept
{
    if (ending_)
        return;
    if (program_active_)
    {
        tick_program();
        return;
    }
    // Backpressure, but an interrupt must not wait behind output it will discard.
    if (!interrupt_ && (output_.space() < 4100 || errors_.space() < 512))
        return;
    if (interrupt_ && (output_.space() < 8 || errors_.space() < 512))
        return;
    if (interrupt_)
    {
        interrupt_ = false;
        reset_line();
        escape_ = 0;
        cr_ = false;
        shell_.interrupt();
        output_.push("^C\r\n");
        status_ = 130;
        completion_override_ = 130;
        if (!running_)
            running_ = shell_.submit("");
        if (output_.space() < 4100 || errors_.space() < 512)
            return;
    }
    if (running_)
    {
        shell_.tick();
        char bytes[4096];
        auto count = shell_.read(bytes, sizeof bytes);
        output_.push({bytes, count});
        count = shell_.read_error(bytes, 512);
        errors_.push({bytes, count});
        if (shell_.program_requested())
        {
            start_program();
            return;
        }
        if (shell_.busy())
            return;
        running_ = false;
        status_ = completion_override_ >= 0 ? completion_override_ : shell_.exit_status();
        completion_override_ = -1;
        if (mode_ == SessionMode::exec)
        {
            ending_ = true;
            return;
        }
    }
    if (output_.space() < 4096 || errors_.space() < 512)
        return;
    for (unsigned i = 0; i < 512 && input_.size; ++i)
    {
        char c = 0;
        input_.read(&c, 1);
        const auto result = edit(c);
        if (result == Edit::line)
        {
            submit_line();
            return;
        }
        if (result == Edit::eof)
        {
            eof_ = true;
            input_.clear();
            break;
        }
    }
    if (eof_ && !input_.size && !running_)
    {
        if (length_ || overflow_ || invalid_)
            submit_line();
        else
            ending_ = true;
    }
}
// `run`/`bun`: the program owns the session until it ends, then the shell carries on (or,
// for exec, the session ends with its status). Mirrors Connection's program mode.
void CommandSession::start_program() noexcept
{
    shell_.program_taken();
    // A failed start leaves the runner failed; tick_program() reports it.
    (void)runner_.start(shell_.program_arguments(), shell_.directory(), columns_, rows_);
    program_active_ = true;
    alternate_ = csi_alt_ = false;
    csi_ = csi_number_ = 0;
    program_ended_at_ = 0;
    to_program_size_ = 0;
}
void CommandSession::tick_program() noexcept
{
    using State = platform::ProgramRunner::State;
    if (interrupt_)
    {
        interrupt_ = false;
        if (!runner_.interrupt())
            runner_.cancel();
    }
    runner_.tick();
    if (runner_.state() == State::failed)
    {
        end_program();
        return;
    }
    feed_program();
    for (unsigned round = 0; round < 4 && output_.space() >= 4100; ++round)
    {
        char bytes[4096];
        const auto result = runner_.read(bytes, std::min(sizeof bytes, output_.space() - 4));
        if (!result.count)
            break;
        const std::string_view text(bytes, result.count);
        if (terminal_)
            watch_screen(text);
        output_.push(text);
    }
    if (runner_.state() == State::finished)
    {
        if (!program_ended_at_)
            program_ended_at_ = now_ms();
        // Its last output can trail the exit report a little; a child it left running may
        // hold the output open, so do not wait for ever.
        if (runner_.output_closed() || now_ms() - program_ended_at_ > 1000)
            end_program();
    }
}
void CommandSession::feed_program() noexcept
{
    for (unsigned i = 0; i < 512 && input_.size && to_program_size_ + 514 <= to_program_.size();
         ++i)
    {
        if (terminal_ && !alternate_)
        {
            // Cooked, like the tab's line editor: echo here, send whole lines.
            if (output_.space() < 4 || errors_.space() < 64)
                break;
            char c = 0;
            input_.read(&c, 1);
            if (edit(c) != Edit::line) // EOF cannot reach the program; it is ignored.
                continue;
            output_.push("\r\n");
            if (overflow_)
                errors_.push("Line too long; not sent.\n");
            else if (invalid_)
                errors_.push("Invalid line bytes; not sent.\n");
            else
            {
                std::memcpy(to_program_.data() + to_program_size_, line_.data(), length_);
                to_program_size_ += length_;
                to_program_[to_program_size_++] = '\n';
            }
            reset_line();
            continue;
        }
        char c = 0;
        input_.read(&c, 1);
        if (terminal_ && c == '\r') // Full screen: raw keys, Enter as LF (ICRNL).
            c = '\n';
        to_program_[to_program_size_++] = c;
    }
    // The runner discards input until the program runs, so keep it until then.
    if (!to_program_size_ || runner_.state() != platform::ProgramRunner::State::running)
        return;
    const auto result = runner_.write(to_program_.data(), to_program_size_);
    const auto sent = std::min(result.count, to_program_size_);
    to_program_size_ -= sent;
    std::memmove(to_program_.data(), to_program_.data() + sent, to_program_size_);
}
// Follows the program's switches to and from the alternate screen (raw keys there, as in
// the tab). Sequences can arrive split across reads, so the state persists.
void CommandSession::watch_screen(std::string_view bytes) noexcept
{
    const auto alternate = [this] {
        return csi_number_ == 47 || csi_number_ == 1047 || csi_number_ == 1049;
    };
    for (char c : bytes)
    {
        if (c == 27)
        {
            csi_ = 1;
            continue;
        }
        if (csi_ == 1)
            csi_ = c == '[' ? 2 : 0;
        else if (csi_ == 2)
        {
            csi_ = c == '?' ? 3 : 0;
            csi_number_ = 0;
            csi_alt_ = false;
        }
        else if (csi_ == 3)
        {
            if (c >= '0' && c <= '9')
            {
                if (csi_number_ < 100000)
                    csi_number_ = csi_number_ * 10 + static_cast<unsigned>(c - '0');
            }
            else if (c == ';')
            {
                csi_alt_ = csi_alt_ || alternate();
                csi_number_ = 0;
            }
            else
            {
                if ((c == 'h' || c == 'l') && (csi_alt_ || alternate()))
                    alternate_ = c == 'h';
                csi_ = csi_number_ = 0;
                csi_alt_ = false;
            }
        }
    }
}
void CommandSession::end_program() noexcept
{
    // Retried next tick: a push must never exceed the space left.
    if (output_.space() < 600 || errors_.space() < 256)
        return;
    const auto arguments = shell_.program_arguments();
    auto name = arguments.substr(0, arguments.find('\0'));
    if (const auto slash = name.rfind('/'); slash != std::string_view::npos)
        name.remove_prefix(slash + 1);
    char text[200];
    int status = 127;
    const bool failed = runner_.state() == platform::ProgramRunner::State::failed;
    const bool killed = !failed && runner_.killed();
    if (failed)
        std::snprintf(text, sizeof text, "%s", runner_.failure());
    else if (killed)
    {
        status = 128 + runner_.status();
        std::snprintf(text, sizeof text, "[%.*s stopped by signal %d]",
                      static_cast<int>(name.size()), name.data(), runner_.status());
    }
    else
    {
        status = runner_.status();
        std::snprintf(text, sizeof text, "[%.*s exited with status %d]",
                      static_cast<int>(name.size()), name.data(), status);
    }
    if (terminal_ && alternate_)
        output_.push("\033[?1049l\033[0m"); // A program that ended mid-screen leaves it readable.
    runner_.stop();
    program_active_ = alternate_ = csi_alt_ = false;
    to_program_size_ = 0;
    program_ended_at_ = 0;
    csi_ = csi_number_ = 0;
    reset_line();
    escape_ = 0;
    cr_ = false;
    if (mode_ == SessionMode::shell)
    {
        char message[240];
        std::snprintf(message, sizeof message, "\n%s\n", text);
        shell_.program_finished(message, status);
        return;
    }
    // Exec: a normal exit adds nothing, so the output is exactly the program's.
    if (failed || killed)
    {
        errors_.push(text);
        errors_.push("\n");
    }
    shell_.program_finished("", status);
}
std::size_t CommandSession::read_stdout(char *destination, std::size_t capacity) noexcept
{
    return output_.read(destination, capacity);
}
std::size_t CommandSession::read_stderr(char *destination, std::size_t capacity) noexcept
{
    return errors_.read(destination, capacity);
}
bool CommandSession::finished() const noexcept
{
    return ending_ && !output_.size && !errors_.size;
}
void CommandSession::close() noexcept
{
    runner_.stop(); // The launcher kills the program when its control link closes.
    program_active_ = alternate_ = false;
    to_program_size_ = 0;
    shell_.reset();
    input_.clear();
    output_.clear();
    errors_.clear();
    line_ = {};
    length_ = 0;
    running_ = false;
    ending_ = true;
    eof_ = true;
    status_ = 130;
}
} // namespace term::ssh
