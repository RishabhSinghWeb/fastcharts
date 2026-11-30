// backup.cpp - see backup.h
#include "backup.h"

#include <dirent.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "app.h"
#include "platform.h"

namespace {

pid_t writer = -1;
std::string writerPath;
uint64_t writerEdit = 0, writerLive = 0;
uint64_t doneEdit = 0, doneLive = 0;  // document versions covered by the last backup
double lastT = 0;                     // when the last backup started
std::string lastResult = "none yet";
char crashPath[4096];                 // prepared outside the signal handler
std::string session;                  // start time, names crash files

std::string stem() {
    std::string s = A.path.empty() ? "untitled" : A.path.substr(A.path.find_last_of('/') + 1);
    if (size_t dot = s.find_last_of('.'); dot != std::string::npos && dot > 0) s = s.substr(0, dot);
    for (char& c : s)
        if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') c = '_';
    return s.empty() ? "untitled" : s;
}

bool changed() { return A.doc.editVersion != doneEdit || A.liveEdits != doneLive; }

void prune() {
    std::string dir = backupDir(), pre = stem() + "_";
    std::vector<std::string> files;  // timestamps
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() == pre.size() + 19 + 7 && n.compare(0, pre.size(), pre) == 0 && n.compare(n.size() - 7, 7, ".fchart") == 0)
                files.push_back(n.substr(pre.size(), 19));
        }
        closedir(d);
    }
    std::sort(files.rbegin(), files.rend());  // newest first; the timestamp sorts as text
    std::string lastHour;
    int hours = 0;
    for (size_t i = 0; i < files.size(); i++) {
        bool keep = int(i) < S.backupKeep;
        if (!keep && files[i].substr(0, 13) != lastHour && hours < S.backupHours) keep = true, hours++;  // YYYY-MM-DD_HH
        if (int(i) >= S.backupKeep) lastHour = files[i].substr(0, 13);
        if (!keep) unlink((dir + "/" + pre + files[i] + ".fchart").c_str());
    }
}

void collect(bool block) {
    if (writer <= 0) return;
    int st = 0;
    pid_t r = waitpid(writer, &st, block ? 0 : WNOHANG);
    if (r == 0) return;
    writer = -1;
    if (r > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
        doneEdit = writerEdit, doneLive = writerLive;
        lastResult = writerPath + " at " + timestampNow("%H:%M:%S");
        A.log.push_back({timestampNow("%H:%M:%S"), "backup: " + writerPath});
        prune();
    } else {
        lastResult = "FAILED: " + writerPath;
        setStatus("backup failed: " + writerPath, true);
    }
}

void onFatalSignal(int sig) {
    static volatile sig_atomic_t entered = 0;
    if (entered) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }
    entered = 1;
    const char m[] = "fastchart: crashed; writing an emergency backup\n";
    ssize_t ignored = write(2, m, sizeof m - 1);
    pid_t pid = fork();
    if (pid == 0) {  // the child is disposable: if the document is damaged it dies instead of the save hanging
        alarm(120);
        std::string err;
        A.doc.save(crashPath, err);
        _exit(0);
    }
    if (pid > 0) {
        for (int i = 0; i < 1200 && waitpid(pid, nullptr, WNOHANG) == 0; i++) {
            struct timespec ts{0, 100000000};
            nanosleep(&ts, nullptr);
        }
        kill(pid, SIGKILL);
        ignored = write(2, crashPath, strlen(crashPath));
        ignored = write(2, "\n", 1);
    }
    (void)ignored;
    signal(sig, SIG_DFL);
    raise(sig);
}

}  // namespace

std::string backupDir() {
    static std::string d;
    if (d.empty()) d = dataDir() + "/backups", makeDirs(d);
    return d;
}

void backupInit() {
    session = timestampNow("%Y-%m-%d_%H-%M-%S");
    lastT = now();
    static char altStack[1 << 16];  // so a stack overflow can still run the handler
    stack_t ss{};
    ss.ss_sp = altStack, ss.ss_size = sizeof altStack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_handler = onFatalSignal;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) sigaction(s, &sa, nullptr);
    signal(SIGHUP, SIG_IGN);  // closing the terminal it was started from keeps the window open
    signal(SIGPIPE, SIG_IGN);
}

double backupDueIn() {
    if (!S.backups || !changed() || writer > 0) return -1;
    return std::max(0.0, lastT + S.backupMinutes * 60.0 - now());
}

void backupTick() {
    snprintf(crashPath, sizeof crashPath, "%s/%s_%s_crash.fchart", backupDir().c_str(), stem().c_str(), session.c_str());
    if (A.scripted) return;  // test runs keep the user's backup folder clean
    collect(false);
    if (backupDueIn() == 0) backupNow(false);
}

void backupNow(bool wait) {
    collect(true);
    if (!changed()) return;
    writerPath = backupDir() + "/" + stem() + "_" + timestampNow("%Y-%m-%d_%H-%M-%S") + ".fchart";
    writerEdit = A.doc.editVersion, writerLive = A.liveEdits;
    lastT = now();
    fflush(stdout), fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        std::string err;
        bool ok = A.doc.save(writerPath, err);
        _exit(ok ? 0 : 1);
    }
    if (pid < 0) {  // no fork (out of memory?): write from here
        std::string err;
        bool modified = A.doc.modified;
        bool ok = A.doc.save(writerPath, err);
        A.doc.modified = modified;
        if (ok) doneEdit = writerEdit, doneLive = writerLive, prune();
        else setStatus("backup failed: " + err, true);
        return;
    }
    writer = pid;
    if (wait) collect(true);
}

void backupMarkClean() { doneEdit = A.doc.editVersion, doneLive = A.liveEdits, lastT = now(); }

void backupOnExit() {
    if (S.backups) backupNow(true);
    collect(true);
    prune();
}

void emergencySave() {
    std::string err;
    if (A.doc.save(crashPath, err)) fprintf(stderr, "fastchart: emergency backup %s\n", crashPath);
    else fprintf(stderr, "fastchart: emergency backup failed: %s\n", err.c_str());
}

std::string backupInfo() {
    char b[256];
    double due = backupDueIn();
    snprintf(b, sizeof b, "every %.1f min, keep %d + %d hourly%s; next %s", double(S.backupMinutes), S.backupKeep,
             S.backupHours, S.backups ? "" : " (OFF)", due < 0 ? "when something changes" : (std::to_string(int(due)) + " s").c_str());
    return backupDir() + "\nlast: " + lastResult + "\n" + b;
}
