// PS5Term - owned, bounded line interpreter. GPL-3.0-or-later.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include "platform/bun_install.hpp"
#include "platform/directory.hpp"
#include "platform/disk_usage.hpp"
#include "platform/filename_expansion.hpp"
#include "../backend/ps5term_pipeline.h"
namespace term
{
class BuiltinShell
{
  public:
    explicit BuiltinShell(std::string_view directory = "/data", bool interactive = true) noexcept;
    ~BuiltinShell();
    BuiltinShell(const BuiltinShell &) = delete;
    BuiltinShell &operator=(const BuiltinShell &) = delete;
    bool submit(std::string_view command) noexcept;
    void reset(std::string_view directory = "/data") noexcept;
    void tick() noexcept;
    bool interrupt() noexcept;
    std::size_t read(char *destination, std::size_t capacity) noexcept;
    std::size_t read_error(char *destination, std::size_t capacity) noexcept;
    int exit_status() const noexcept
    {
        return exit_status_;
    }
    bool busy() const noexcept;
    // Largest text a filter, a pipe stage or one command's terminal output can hold.
    static constexpr std::size_t text_limit = 512 * 1024;
    // `bun` copies Bun from app_root to target before running it from there.
    // Tests use their own folders; both strings must outlive the shell.
    void configure_bun(const char *app_root, const char *target) noexcept
    {
        bun_app_root_ = app_root;
        bun_target_ = target;
    }
    // A run waiting for its tab: NUL-separated arguments (the first an absolute path).
    bool program_requested() const noexcept
    {
        return state_ == State::program && !program_taken_;
    }
    std::string_view program_arguments() const noexcept
    {
        return {program_args_.data(), program_args_size_};
    }
    std::string_view directory() const noexcept
    {
        return cwd_.data();
    }
    void program_taken() noexcept
    {
        program_taken_ = true;
    }
    // The program ended (or never started): print why and return to the prompt.
    void program_finished(std::string_view message, int status) noexcept;

  private:
    enum class State
    {
        idle,
        pending,
        listing,
        reading,
        copying,
        hashing,
        sleeping,
        measuring,
        expanding,
        program
    };
    // Allocated when first needed and released when the command line ends.
    enum Slot
    {
        slot_pipe_a,
        slot_pipe_b,
        slot_file,
        slot_spill,
        slot_count
    };
    State state_ = State::idle;
    std::array<char, 1024> cwd_{}, previous_cwd_{};
    std::array<char, 513> command_{};
    std::size_t list_position_ = 0;
    char list_connector_ = ';';
    bool list_checked_ = false;
    std::array<char, 4096> output_{};
    std::size_t size_ = 0;
    std::array<char, 512> errors_{};
    std::size_t error_size_ = 0;
    bool interactive_ = true;
    int exit_status_ = 0;
    platform::DirectoryCursor directory_{};
    int file_ = -1, copy_out_ = -1;
    bool cancelled_ = false;
    std::array<char *, slot_count> buffers_{};
    std::size_t spill_size_ = 0, spill_sent_ = 0;
    bool spill_then_complete_ = false;
    // Pipeline
    Ps5termPipeline pipeline_{};
    int pipe_stage_ = 0;
    std::size_t pipe_in_size_ = 0;
    std::size_t pipe_out_size_ = 0;
    bool pipe_which_ = false;
    bool piping_ = false;
    int redir_fd_ = -1, err_fd_ = -1;
    int io_error_ = 0;
    const char *command_name_ = nullptr;
    // Multi-operand commands
    int argc_ = 0, operand_ = 0;
    char **argv_ = nullptr;
    bool wrote_ = false;
    char last_byte_ = 0;
    // ls
    bool ls_all_ = false, ls_long_ = false, ls_human_ = false, ls_header_ = false;
    std::size_t ls_names_ = 0, ls_count_ = 0;
    std::array<char, 1024> ls_directory_{};
    // sha256sum
    std::array<std::uint32_t, 8> sha_state_{};
    std::array<unsigned char, 64> sha_block_{};
    std::uint64_t sha_total_ = 0;
    // sleep
    std::uint64_t sleep_until_ = 0;
    std::unique_ptr<platform::DiskUsage> disk_usage_;
    const char *du_label_ = nullptr;
    bool du_human_ = false;
    std::unique_ptr<platform::FilenameExpansion> filename_expansion_;
    std::array<unsigned char, 1024> protection_{};
    // Environment variables
    static constexpr int max_env_ = 24;
    struct EnvEntry
    {
        char key[32]{};
        char value[128]{};
    };
    std::array<EnvEntry, max_env_> env_{};
    int env_count_ = 0;
    bool program_taken_ = false;
    std::array<char, 6144> program_args_{};
    std::size_t program_args_size_ = 0;
    const char *bun_app_root_ = platform::bun_app_root, *bun_target_ = platform::bun_target;
    // Variable expansion
    std::array<char, 513> item_{};
    std::array<char, 1024> expanded_{};
    // Core helpers
    bool path(std::string_view value, std::array<char, 1024> &result,
              bool normalize = true) const noexcept;
    void append(std::string_view value) noexcept;
    void put_terminal(std::string_view value) noexcept;
    void report(std::string_view message) noexcept;
    void finish() noexcept;
    void complete_item() noexcept;
    void error(int code) noexcept;
    void diagnostic(std::string_view message, int status) noexcept;
    void usage(const char *text) noexcept;
    void close_resources() noexcept;
    void release_buffers() noexcept;
    char *buffer(Slot) noexcept;
    bool check_line() noexcept;
    void next_item() noexcept;
    bool open_output(const char *name, bool append_mode, int &fd) noexcept;
    bool prepare_pipeline() noexcept;
    // `run`, `bun`, `bunx` and bin shims: the owner (tab or SSH session) runs the program
    // (see program_requested()).
    bool program_can_run(const char *name) noexcept;
    void request_program(const char *name, std::initializer_list<const char *> lead, int argc,
                         char **argv, int first) noexcept;
    // Checks that the program can run, then makes sure Bun is in bun_target_ and sets program
    // to its path. Reports a failure as `name` and returns false.
    bool prepare_bun(const char *name, std::array<char, 1024> &program) noexcept;
    // Runs the shim user-bin/NAME (see binshim_format.h) if there is one; false if not.
    bool run_bun_bin(int argc, char **argv) noexcept;
    // Pipeline helpers
    char *pipe_in_ptr() noexcept
    {
        return buffer(pipe_which_ ? slot_pipe_b : slot_pipe_a);
    }
    char *pipe_out_ptr() noexcept
    {
        return buffer(pipe_which_ ? slot_pipe_a : slot_pipe_b);
    }
    std::string_view pipe_input() noexcept;
    bool has_stdin() const noexcept
    {
        return pipe_stage_ > 0 || pipeline_.redir_in;
    }
    bool input_text(int arg, int argc, char **argv, std::string_view &text) noexcept;
    void execute_command(int argc, char **argv) noexcept;
    void system_command(std::string_view cmd, int argc, char **argv) noexcept;
    void advance_pipe() noexcept;
    // Commands with state across ticks
    void cat_next() noexcept;
    void ls_next() noexcept;
    void ls_flush() noexcept;
    void ls_print(const char *directory, const char *name) noexcept;
    void copy_step() noexcept;
    void hash_step() noexcept;
    void du_step() noexcept;
    void glob_step() noexcept;
    void begin_pipeline() noexcept;
    void sha_update(const unsigned char *data, std::size_t size) noexcept;
    bool start_copy(const char *source, const char *destination) noexcept;
    // Environment helpers
    const char *env_get(std::string_view key) const noexcept;
    bool env_set(std::string_view key, std::string_view value) noexcept;
    void env_unset(std::string_view key) noexcept;
    bool expand_vars(const char *in, char *out, std::size_t cap) const noexcept;
};
} // namespace term
