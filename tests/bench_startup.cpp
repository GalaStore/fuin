// SPDX-License-Identifier: MIT
// Start-up time and memory of the fuin binary, with HOME and the XDG folders in a temporary folder:
// `fuin --version` and `fuin --mcp` answering initialize (median wall time and peak RSS of 21 runs), the libraries the
// dynamic loader maps for them, and the GUI opening a small folder offscreen: time to the first rendered frame (median
// of 7) and RSS and mapped libraries once idle. Fails when --version takes 10 ms or more or 15 MiB or more, or the
// first frame 80 ms or more.
//   bench_startup <fuin> [runs]
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {

using Clock = std::chrono::steady_clock;

std::vector<std::string> g_env;

double msSince(Clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

pid_t spawn(const std::vector<std::string> &args, int in, int out, int err, const std::vector<std::string> &extraEnv = {})
{
    std::vector<char *> argv, envp;
    for (const auto &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    for (const std::vector<std::string> *list : {&std::as_const(g_env), &extraEnv})
        for (const auto &e : *list)
            envp.push_back(const_cast<char *>(e.c_str()));
    envp.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in, 0);
    posix_spawn_file_actions_adddup2(&fa, out, 1);
    posix_spawn_file_actions_adddup2(&fa, err, 2);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        std::fprintf(stderr, "cannot start %s: %s\n", argv[0], std::strerror(rc));
        std::exit(1);
    }
    return pid;
}

struct Run {
    double ms;
    long rssKiB;
};

// Runs fuin with args to completion, feeding it input on stdin.
Run runOnce(const std::string &fuin, const std::vector<std::string> &args, const std::string &input)
{
    int pipeIn[2];
    if (pipe2(pipeIn, O_CLOEXEC) != 0)
        std::exit(1);
    const int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
    std::vector<std::string> argv{fuin};
    argv.insert(argv.end(), args.begin(), args.end());
    const auto t0 = Clock::now();
    const pid_t pid = spawn(argv, pipeIn[0], devnull, devnull);
    close(pipeIn[0]);
    if (!input.empty() && write(pipeIn[1], input.data(), input.size()) < 0)
        std::perror("write");
    close(pipeIn[1]);
    int status = 0;
    rusage ru{};
    wait4(pid, &status, 0, &ru);
    const double ms = msSince(t0);
    close(devnull);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "fuin %s failed (status %d)\n", args.empty() ? "" : args[0].c_str(), status);
        std::exit(1);
    }
    return {ms, ru.ru_maxrss};
}

Run medianOf(int runs, const std::string &fuin, const std::vector<std::string> &args, const std::string &input = {})
{
    runOnce(fuin, args, input);
    std::vector<double> times;
    long rss = 0;
    for (int i = 0; i < runs; ++i) {
        const Run r = runOnce(fuin, args, input);
        times.push_back(r.ms);
        rss = std::max(rss, r.rssKiB);
    }
    std::sort(times.begin(), times.end());
    return {times[times.size() / 2], rss};
}

// Shared libraries the dynamic loader maps for the binary itself (what ldd lists).
int linkedLibraries(const std::string &binary)
{
    int out[2];
    if (pipe2(out, O_CLOEXEC) != 0)
        std::exit(1);
    const int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    const pid_t pid = spawn({binary}, devnull, out[1], devnull, {"LD_TRACE_LOADED_OBJECTS=1"});
    close(out[1]);
    std::string text;
    char buf[4096];
    for (ssize_t n; (n = read(out[0], buf, sizeof buf)) > 0;)
        text.append(buf, size_t(n));
    close(out[0]);
    close(devnull);
    waitpid(pid, nullptr, 0);
    int count = 0;
    for (size_t at = 0; (at = text.find("=>", at)) != std::string::npos; at += 2)
        ++count;
    return count;
}

long statusKiB(pid_t pid, const char *field)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/status");
    for (std::string line; std::getline(f, line);)
        if (line.rfind(field, 0) == 0)
            return std::atol(line.c_str() + std::strlen(field) + 1);
    return -1;
}

size_t mappedLibraries(pid_t pid)
{
    std::ifstream f("/proc/" + std::to_string(pid) + "/maps");
    std::set<std::string> libs;
    for (std::string line; std::getline(f, line);) {
        const auto slash = line.find('/');
        if (slash != std::string::npos && line.find(".so", slash) != std::string::npos)
            libs.insert(line.substr(slash));
    }
    return libs.size();
}

struct Gui {
    double firstFrameMs;
    long idleRssKiB;
    size_t idleLibraries;
};

// Opens the GUI on folder offscreen and waits for the scene graph to report its first frame.
Gui openGui(const std::string &fuin, const std::string &folder)
{
    int err[2];
    if (pipe2(err, O_CLOEXEC) != 0)
        std::exit(1);
    const int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    const auto t0 = Clock::now();
    const pid_t pid = spawn({fuin, folder}, devnull, devnull, err[1],
                            {"QT_QPA_PLATFORM=offscreen", "QT_FORCE_STDERR_LOGGING=1", "QT_LOGGING_RULES=qt.scenegraph.time.renderloop=true"});
    close(err[1]);
    std::string text;
    double frameMs = -1;
    char buf[4096];
    for (ssize_t n; frameMs < 0 && (n = read(err[0], buf, sizeof buf)) > 0;) {
        text.append(buf, size_t(n));
        if (text.find("Frame rendered") != std::string::npos)
            frameMs = msSince(t0);
    }
    if (frameMs < 0) {
        std::fprintf(stderr, "the GUI exited without rendering a frame:\n%s\n", text.c_str());
        std::exit(1);
    }
    // Keep draining stderr while the GUI settles, so its per-frame log never blocks it.
    fcntl(err[0], F_SETFL, O_NONBLOCK);
    for (const auto settled = Clock::now() + std::chrono::seconds(3); Clock::now() < settled;) {
        while (read(err[0], buf, sizeof buf) > 0) { }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    Gui g{frameMs, statusKiB(pid, "VmRSS:"), mappedLibraries(pid)};
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
    close(err[0]);
    close(devnull);
    return g;
}

}

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <fuin> [runs]\n", argv[0]);
        return 2;
    }
    const std::string fuin = argv[1];
    const int runs = argc > 2 ? std::max(1, std::atoi(argv[2])) : 21;

    char tmpl[] = "/tmp/fuin-bench-startup-XXXXXX";
    if (!mkdtemp(tmpl)) {
        std::perror("mkdtemp");
        return 1;
    }
    const std::string root = tmpl, home = root + "/home", runtime = root + "/runtime", folder = home + "/folder";
    for (const auto &d : {home, runtime, folder})
        mkdir(d.c_str(), 0700);
    for (int i = 0; i < 50; ++i)
        std::ofstream(folder + "/file" + std::to_string(i) + ".txt") << "fuin\n";

    for (char **e = environ; *e; ++e) {
        const std::string v = *e;
        if (v.rfind("HOME=", 0) != 0 && v.rfind("XDG_", 0) != 0 && v.rfind("QT_", 0) != 0)
            g_env.push_back(v);
    }
    for (const auto &v : {"HOME=" + home, "XDG_CONFIG_HOME=" + home + "/.config", "XDG_CACHE_HOME=" + home + "/.cache",
                          "XDG_DATA_HOME=" + home + "/.local/share", "XDG_STATE_HOME=" + home + "/.local/state",
                          "XDG_RUNTIME_DIR=" + runtime})
        g_env.push_back(v);

    const Run version = medianOf(runs, fuin, {"--version"});
    const std::string init = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18",)"
                             R"("capabilities":{},"clientInfo":{"name":"bench","version":"1"}}})"
                             "\n";
    const Run mcp = medianOf(runs, fuin, {"--mcp"}, init);
    const int libs = linkedLibraries(fuin);

    std::vector<Gui> guis;
    for (int i = 0; i < 7; ++i)
        guis.push_back(openGui(fuin, folder));
    std::sort(guis.begin(), guis.end(), [](const Gui &a, const Gui &b) { return a.firstFrameMs < b.firstFrameMs; });
    const Gui gui = guis[guis.size() / 2];
    long idleRss = 0;
    for (const auto &g : guis)
        idleRss = std::max(idleRss, g.idleRssKiB);

    std::printf("fuin linked libraries:        %d\n", libs);
    std::printf("fuin --version:               %6.1f ms  %6.1f MiB peak RSS\n", version.ms, version.rssKiB / 1024.0);
    std::printf("fuin --mcp (initialize):      %6.1f ms  %6.1f MiB peak RSS\n", mcp.ms, mcp.rssKiB / 1024.0);
    std::printf("GUI first frame (offscreen):  %6.1f ms\n", gui.firstFrameMs);
    std::printf("GUI idle:                     %6.1f MiB RSS  %zu libraries mapped\n", idleRss / 1024.0, gui.idleLibraries);

    std::string rm = "rm -rf '" + root + "'";
    if (std::system(rm.c_str()) != 0)
        std::fprintf(stderr, "could not remove %s\n", root.c_str());

    bool ok = true;
    if (version.ms >= 10 || version.rssKiB >= 15 * 1024) {
        std::fprintf(stderr, "FAIL: fuin --version must take under 10 ms and 15 MiB\n");
        ok = false;
    }
    if (gui.firstFrameMs >= 80) {
        std::fprintf(stderr, "FAIL: the first frame must come under 80 ms\n");
        ok = false;
    }
    return ok ? 0 : 1;
}
