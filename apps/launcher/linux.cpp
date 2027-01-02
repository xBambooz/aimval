// Installs and updates the game files, then starts the game.
#include "installer.hpp"
#include "release_integrity.hpp"

#include "av/core/json.hpp"
#include "av/platform/window.hpp"

#include <SDL3/SDL_messagebox.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using namespace av::installer;
using Json = nlohmann::json;

namespace {

constexpr unsigned download_workers = 8;
constexpr unsigned download_passes = 6;

struct Options {
    fs::path root;
    fs::path reuse;
    bool play{};
    bool offline{};
    bool repair{};
    bool shortcut{};
    bool help{};
    std::vector<std::string> game;
};

struct Job {
    const File* file{};
    fs::path target;
    std::string commit; // Set for openVaim files, which come from GitHub.
};

std::wstring wide(std::string_view text) { return {text.begin(), text.end()}; }

std::string read(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path.string());
    return {std::istreambuf_iterator(input), {}};
}

void write(const fs::path& path, std::string_view text)
{
    const auto staged = fs::path(path) += ".new";
    std::ofstream output(staged, std::ios::binary);
    output << text;
    output.close();
    if (!output) throw std::runtime_error("Cannot write " + path.string());
    fs::rename(staged, path);
}

fs::path default_root()
{
    // The game starts the copy next to it, which must keep using the same install.
    const auto folder = av::executable_folder();
    if (folder.parent_path().filename() == "versions") return folder.parent_path().parent_path();
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data == '/') return fs::path(data) / "AimVal";
    const char* home = std::getenv("HOME");
    if (!home || !*home) throw std::runtime_error("HOME is not set");
    return fs::path(home) / ".local/share/AimVal";
}

Options parse(int argc, char** argv)
{
    Options options;
    options.root = default_root();
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag(argv[i]);
        const auto value = [&] {
            if (++i >= argc) throw std::runtime_error(std::string(flag) + " needs a value");
            return std::string(argv[i]);
        };
        if (flag == "--root") options.root = fs::absolute(value());
        else if (flag == "--reuse") options.reuse = fs::absolute(value());
        else if (flag == "--play") options.play = true;
        else if (flag == "--offline") options.offline = true;
        else if (flag == "--repair") options.repair = true;
        else if (flag == "--shortcut") options.shortcut = true;
        else if (flag.starts_with("aimval://join/")) {
            options.play = true;
            options.game.insert(options.game.end(), {"--join", std::string(flag.substr(14))});
        } else if (flag.starts_with("aimval://updates")) {
            options.play = true;
        } else if (flag == "--") {
            options.game.assign(argv + i + 1, argv + argc);
            break;
        } else if (flag == "--help") {
            options.help = true;
        } else {
            throw std::runtime_error("Unknown option " + std::string(flag) + ". See --help.");
        }
    }
    return options;
}

std::string encoded(std::string_view path)
{
    std::string result;
    for (const unsigned char c : path) {
        if (std::isalnum(c) || std::string_view("/-._~").find(static_cast<char>(c)) != std::string_view::npos) result += static_cast<char>(c);
        else result += std::format("%{:02X}", c);
    }
    return result;
}

// Wine and Windows installs keep the same files, so a repair or a second install can copy them.
fs::path reusable(const fs::path& folder, const Job& job)
{
    if (folder.empty()) return {};
    std::error_code error;
    if (!job.commit.empty()) {
        const auto path = folder / "content" / job.commit / "upstream" / job.file->path;
        return fs::is_regular_file(path, error) ? path : fs::path{};
    }
    for (fs::directory_iterator it(folder / "versions", error), end; !error && it != end; it.increment(error)) {
        const auto path = it->path() / job.file->path;
        std::error_code missing;
        if (fs::file_size(path, missing) == job.file->size && !missing) return path;
    }
    return {};
}

bool intact(const fs::path& path, const Job& job)
{
    std::error_code error;
    if (fs::file_size(path, error) != job.file->size || error) return false;
    return verify_download(path, *job.file, !job.commit.empty());
}

class Progress {
public:
    Progress(std::string label, std::uint64_t total) : label_(std::move(label)), total_(total) {}
    ~Progress() { if (shown_) std::cout << '\n'; }

    void add(std::uint64_t bytes)
    {
        std::scoped_lock lock(mutex_);
        done_ += bytes;
        const auto now = std::chrono::steady_clock::now();
        if (now < next_ && done_ < total_) return;
        next_ = now + std::chrono::milliseconds(isatty(STDOUT_FILENO) ? 200 : 5000);
        shown_ = true;
        std::cout << (isatty(STDOUT_FILENO) ? "\r" : "\n")
                  << std::format("{} {:3}%  {:.1f} of {:.1f} MB", label_, total_ ? std::min<std::uint64_t>(100, 100 * done_ / total_) : 100,
                                 done_ / 1e6, total_ / 1e6) << std::flush;
    }

private:
    std::mutex mutex_;
    std::string label_;
    std::uint64_t total_{};
    std::uint64_t done_{};
    std::chrono::steady_clock::time_point next_{};
    bool shown_{};
};

template<class Work>
void parallel(std::size_t count, unsigned workers, Work work)
{
    std::atomic<std::size_t> next{};
    std::exception_ptr failure;
    std::mutex mutex;
    {
        std::vector<std::jthread> threads;
        for (unsigned i = 0; i < std::min<std::size_t>(workers, count); ++i) {
            threads.emplace_back([&] {
                try {
                    for (std::size_t index; (index = next++) < count;) work(index);
                } catch (...) {
                    std::scoped_lock lock(mutex);
                    if (!failure) failure = std::current_exception();
                    next = count;
                }
            });
        }
    }
    if (failure) std::rethrow_exception(failure);
}

void fetch(DownloadSession& session, const fs::path& cache, const Job& job, Progress& progress)
{
    const auto& file = *job.file;
    const bool upstream = !job.commit.empty();
    const auto partial = cache / (file.hash + ".partial");
    const auto url = upstream
        ? L"https://raw.githubusercontent.com/unkwsr/open-aim/" + wide(job.commit) + L"/" + wide(encoded(file.path))
        : std::wstring(live_feed_url) + L"blobs/" + wide(file.hash);
    std::error_code error;
    if (file.packed_size && !upstream) {
        const auto packed = cache / (file.hash + ".zst.partial");
        if (fs::file_size(packed, error) > file.packed_size && !error) fs::remove(packed);
        if (fs::file_size(packed, error) != file.packed_size || error) {
            session.download(url + L".zst", {}, packed, [&](std::uint64_t written, std::uint64_t) {
                if (written > file.packed_size) throw std::runtime_error("The download is too large");
            });
        }
        unpack_zstd(packed, partial, file.size);
        fs::remove(packed);
    } else {
        if (fs::file_size(partial, error) >= file.size && !error) fs::remove(partial);
        session.download(url, {}, partial, [&](std::uint64_t written, std::uint64_t) {
            if (written > file.size) throw std::runtime_error("The download is too large");
        });
    }
    if (!verify_download(partial, file, upstream)) {
        fs::remove(partial);
        throw std::runtime_error("The downloaded file is damaged");
    }
    fs::create_directories(job.target.parent_path());
    promote_download(partial, job.target, file);
    progress.add(file.size);
}

void obtain(const Options& options, const std::vector<Job>& jobs)
{
    const auto cache = options.root / "downloads";
    fs::create_directories(cache);
    std::uint64_t total = 0;
    for (const auto& job : jobs) total += job.file->size;

    std::vector<const Job*> missing;
    std::mutex mutex;
    {
        Progress progress("Checking files", total);
        parallel(jobs.size(), std::max(2u, std::thread::hardware_concurrency() / 2), [&](std::size_t index) {
            const auto& job = jobs[index];
            bool ready = intact(job.target, job);
            if (!ready) {
                if (const auto source = reusable(options.reuse, job); !source.empty() && intact(source, job)) {
                    fs::create_directories(job.target.parent_path());
                    fs::copy_file(source, job.target, fs::copy_options::overwrite_existing);
                    ready = intact(job.target, job);
                }
            }
            if (!ready) {
                std::scoped_lock lock(mutex);
                missing.push_back(&job);
            }
            progress.add(job.file->size);
        });
    }

    // One dropped connection must not stop the other files. Failed ones get another pass.
    std::string last_error;
    for (unsigned pass = 0; !missing.empty(); ++pass) {
        if (pass == download_passes) {
            throw std::runtime_error(std::format("{} files could not be downloaded.\n{}\nRun the launcher again to continue.",
                                                 missing.size(), last_error));
        }
        if (pass) {
            std::cout << std::format("{} files failed, trying again ({})\n", missing.size(), last_error);
            std::this_thread::sleep_for(std::chrono::seconds(1u << pass));
        }
        std::ranges::sort(missing, std::greater{}, [](const Job* job) { return job->file->size; });
        std::uint64_t bytes = 0;
        for (const auto* job : missing) bytes += job->file->size;
        if (fs::space(cache).available < bytes + bytes / 10)
            throw std::runtime_error(std::format("Not enough space in {}. {:.1f} GB needed.", options.root.string(), bytes * 1.1 / 1e9));
        Progress progress("Downloading", bytes);
        std::vector<const Job*> failed;
        std::atomic<std::uint64_t> site_retry{}, github_retry{};
        std::atomic<std::size_t> next{};
        std::vector<std::jthread> threads;
        for (unsigned i = 0; i < std::min<std::size_t>(download_workers, missing.size()); ++i) {
            threads.emplace_back([&] {
                DownloadSession session;
                for (std::size_t index; (index = next++) < missing.size();) {
                    const auto& job = *missing[index];
                    session.retry_at = job.commit.empty() ? &site_retry : &github_retry;
                    try {
                        fetch(session, cache, job, progress);
                    } catch (const std::exception& error) {
                        std::scoped_lock lock(mutex);
                        last_error = job.file->path + ": " + error.what();
                        failed.push_back(&job);
                    }
                }
            });
        }
        threads.clear();
        missing = std::move(failed);
    }
}

Manifest latest(const Options& options, std::string& envelope)
{
    const auto partial = options.root / "manifest.partial";
    DownloadSession session;
    const auto get = [&](std::wstring_view name) {
        fs::remove(partial);
        session.download(std::wstring(live_feed_url) + std::wstring(name), {}, partial);
        auto bytes = read(partial);
        fs::remove(partial);
        return bytes;
    };
    for (int attempt = 0; attempt != 3; ++attempt) {
        const auto channels = read_channels(get(L"channels.json"));
        envelope = get(L"live/manifest.json");
        auto manifest = read_manifest(envelope);
        if (const auto live = channels.find("live"); live != channels.end() && live->second == manifest.version) return manifest;
    }
    throw std::runtime_error("A new version is being published. Try again in a moment.");
}

bool windows_only(std::string_view path)
{
    return path.ends_with(".exe") || path.ends_with(".dll") || path.ends_with(".pdb");
}

int run(const fs::path& program, const std::vector<std::string>& arguments)
{
    const auto child = fork();
    if (child < 0) throw std::runtime_error("Cannot start " + program.string());
    if (!child) {
        std::vector<char*> argv{const_cast<char*>(program.c_str())};
        for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
        argv.push_back(nullptr);
        if (!chdir(program.parent_path().c_str())) execv(program.c_str(), argv.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

void environment(const fs::path& content)
{
    setenv("AIMVAL_UPSTREAM", (content / "upstream").c_str(), 1);
    setenv("AIMVAL_PACK_ROOT", (content / "packs").c_str(), 1);
}

void install_binaries(const fs::path& game)
{
    for (const auto* name : {"aimval", "aimval_import", "aimval-launcher"}) {
        const auto source = av::executable_folder() / name;
        const auto target = game / name;
        std::error_code error;
        if (fs::equivalent(source, target, error)) continue;
        const auto staged = fs::path(target) += ".new";
        fs::copy_file(source, staged, fs::copy_options::overwrite_existing);
        fs::rename(staged, target);
    }
}

void update(const Options& options)
{
    std::string envelope;
    const auto manifest = latest(options, envelope);
    const auto game = options.root / "versions" / manifest.version;
    const auto content = options.root / "content" / manifest.upstream_commit;
    const auto current = options.root / "current.json";
    const auto state = fs::exists(current) ? Json::parse(read(current), nullptr, false) : Json{};
    const bool installed = state.is_object() && state.value("version", "") == manifest.version;

    if (!installed || options.repair) {
        std::vector<Job> jobs;
        for (const auto& file : manifest.files)
            if (!windows_only(file.path)) jobs.push_back({&file, game / file.path, {}});
        for (const auto& file : manifest.content)
            jobs.push_back({&file, content / "upstream" / file.path, manifest.upstream_commit});
        obtain(options, jobs);
    }
    install_binaries(game);

    if (!installed || options.repair) {
        std::cout << "Preparing game files. This takes a few minutes the first time." << std::endl;
        fs::create_directories(content / "packs");
        environment(content);
        setenv("AIMVAL_RELEASE_PACK_VALIDATION", "1", 1);
        const int result = run(game / "aimval_import", {"--all"});
        unsetenv("AIMVAL_RELEASE_PACK_VALIDATION");
        if (result) throw std::runtime_error(std::format("The game files could not be prepared (exit code {}).", result));
        write(game / "version.json", Json{{"version", manifest.version}, {"channel", "live"}}.dump());
        write(game / release_proof_name, envelope);
        write(current, Json{{"version", manifest.version}, {"slot", manifest.version}, {"channel", "live"},
                            {"content", manifest.upstream_commit}, {"notes", manifest.notes}}.dump());
    }
    std::cout << "AimVal " << manifest.version << " is ready." << std::endl;
}

// Adds AimVal to the app menu and opens aimval:// invites with it.
void add_shortcut(const Options& options)
{
    const char* data = std::getenv("XDG_DATA_HOME");
    const auto applications = (data && *data == '/' ? fs::path(data)
        : fs::path(std::getenv("HOME")) / ".local/share") / "applications";
    fs::create_directories(applications);
    write(applications / "aimval.desktop", std::format(
        "[Desktop Entry]\nType=Application\nName=AimVal\nComment=Aim trainer\n"
        "Exec=\"{}\" --root \"{}\" --play %u\nTerminal=false\nCategories=Game;\n"
        "MimeType=x-scheme-handler/aimval;\nStartupWMClass=aimval\n",
        (av::executable_folder() / "aimval-launcher").string(), options.root.string()));
    // Invite links only open once the desktop has indexed the file.
    run("/usr/bin/env", {"update-desktop-database", applications.string()});
}

[[noreturn]] void play(const Options& options)
{
    const auto path = options.root / "current.json";
    if (!fs::exists(path)) throw std::runtime_error("AimVal is not installed yet. Run the launcher without --offline.");
    const auto state = Json::parse(read(path));
    const auto game = options.root / "versions" / state.at("slot").get<std::string>();
    environment(options.root / "content" / state.at("content").get<std::string>());
    const auto program = game / "aimval";
    std::vector<char*> argv{const_cast<char*>(program.c_str())};
    for (const auto& argument : options.game) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    fs::current_path(game);
    execv(program.c_str(), argv.data());
    throw std::runtime_error("Cannot start " + program.string());
}

}

int main(int argc, char** argv)
{
    bool window = false;
    try {
        const auto options = parse(argc, argv);
        if (options.help) {
            std::cout << "aimval-launcher [--play] [--offline] [--repair] [--shortcut] [--root DIR] [--reuse DIR] [-- GAME OPTIONS]\n"
                         "  --play      start the game once it is up to date\n"
                         "  --offline   skip the update check\n"
                         "  --repair    check every file again\n"
                         "  --shortcut  add AimVal to the app menu\n"
                         "  --root      install folder, " << options.root.string() << " by default\n"
                         "  --reuse     copy matching files from another AimVal install\n";
            return 0;
        }
        window = options.play && !isatty(STDERR_FILENO);
        fs::create_directories(options.root);
        const int lock = open((options.root / ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lock < 0) throw std::runtime_error("Cannot write to " + options.root.string());
        if (flock(lock, LOCK_EX | LOCK_NB)) throw std::runtime_error("The AimVal launcher is already running.");
        if (!options.offline) {
            try {
                update(options);
            } catch (const std::exception& error) {
                // An installed game still works without the update server.
                if (!options.play || !fs::exists(options.root / "current.json")) throw;
                std::cerr << "Update skipped: " << error.what() << '\n';
            }
        }
        if (options.shortcut) add_shortcut(options);
        if (options.play) play(options);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "aimval-launcher: " << error.what() << '\n';
        if (window) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AimVal", error.what(), nullptr);
        return 1;
    }
}
