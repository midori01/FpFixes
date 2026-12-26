#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "zygisk.hpp"

namespace {

constexpr int kMaxTries = 8;
constexpr size_t kMountInfoCap = 256 * 1024;

struct HeldNamespace {
    int fd;
    ino_t ino;
};

ssize_t read_file(int dir, const char *path, char *buf, size_t cap) {
    int fd = openat(dir, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t len = 0;
    ssize_t n;
    while (len < cap - 1 && (n = TEMP_FAILURE_RETRY(read(fd, buf + len, cap - 1 - len))) > 0) len += n;
    close(fd);
    buf[len] = '\0';
    return static_cast<ssize_t>(len);
}

// Config lines look like "name=1 value value ...", with 0 for a fix that is off.
// Returns the values of a fix that is on, else nullptr.
const char *values_of(const char *config, const char *name) {
    size_t len = strlen(name);
    while (*config) {
        if (strncmp(config, name, len) == 0 && config[len] == '=') {
            return config[len + 1] == '1' ? config + len + 2 : nullptr;
        }
        config += strcspn(config, "\n");
        config += strspn(config, "\n");
    }
    return nullptr;
}

bool is_listed(const char *config, const char *fix, const char *process) {
    const char *value = values_of(config, fix);
    size_t len = strlen(process);
    while (value && *value && *value != '\n') {
        value += strspn(value, " ");
        size_t word = strcspn(value, " \n");
        if (word == len && memcmp(value, process, len) == 0) return true;
        value += word;
    }
    return false;
}

// Counts the ID gaps right after read-only top-level mounts (/product, /vendor, ...).
int count_gaps(char *info) {
    int gaps = 0, prev = 0;
    bool prev_ro_top = false;
    char *save = nullptr;
    for (char *line = strtok_r(info, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
        int id;
        char target[256], options[256];
        if (sscanf(line, "%d %*d %*s %*s %255s %255s", &id, target, options) != 3) return -1;
        if (prev_ro_top && id != prev + 1) ++gaps;
        prev = id;
        prev_ro_top = strchr(target + 1, '/') == nullptr &&
                      (strcmp(options, "ro") == 0 || strncmp(options, "ro,", 3) == 0);
    }
    return prev ? gaps : -1;
}

int current_gaps() {
    char *buf = static_cast<char *>(malloc(kMountInfoCap));
    if (!buf) return -1;
    int gaps = read_file(AT_FDCWD, "/proc/self/mountinfo", buf, kMountInfoCap) > 0 ? count_gaps(buf) : -1;
    free(buf);
    return gaps;
}

int open_namespace() { return open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC); }

// The kernel gives a copied mount namespace the lowest free mount IDs. Copy it until the
// copy has no gaps and keep the earlier copies open, so that the scattered IDs stay taken
// while zygote creates the app's own namespace.
class IdTidy {
public:
    template <typename Exempt>
    void hold(Exempt exempt) {
        int original = open_namespace();
        if (original < 0) return;
        int first = -1, gaps = -1, tries = 0;
        while (tries < kMaxTries && unshare(CLONE_NEWNS) == 0) {
            ++tries;
            gaps = current_gaps();
            if (first < 0) first = gaps;
            if (gaps <= 0) break;
            struct stat st{};
            int fd = open_namespace();
            if (fd < 0) break;
            if (fstat(fd, &st) != 0 || !exempt(fd)) {
                close(fd);
                break;
            }
            held_[count_++] = {fd, st.st_ino};
        }
        if (setns(original, CLONE_NEWNS) != 0) gaps = -1;
        close(original);
        if (gaps != 0) release();
        __android_log_print(ANDROID_LOG_INFO, "FpFixes", "gaps %d -> %d, tries %d", first, gaps, tries);
    }

    void release() {
        for (int i = 0; i < count_; ++i) {
            struct stat st{};
            if (fstat(held_[i].fd, &st) == 0 && st.st_ino == held_[i].ino) close(held_[i].fd);
        }
        count_ = 0;
    }

private:
    HeldNamespace held_[kMaxTries]{};
    int count_ = 0;
};

// LSPosed sends a few short writes to its companion in every app process but skips isolated
// ones. Match the count there so that both kinds look the same.
void balance_writes(int count) {
    int fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    for (int i = 0; i < count; ++i) {
        [[maybe_unused]] ssize_t n = write(fd, "", 1);
    }
    close(fd);
}

// Samsung's SOTER service signs without a prompt as long as the last fingerprint unlock counts.
// Inside that service, fail the sign call of listed apps, which then get an error code.
constexpr char kSoterProcess[] = "com.tencent.soter.soterserver";
constexpr jint kFinishSign = 11;  // vendor.samsung.hardware.soter@3.0::ISehSoter

char soter_config[4096];
void (*orig_transact)(JNIEnv *, jobject, jint, jobject, jobject, jint);

bool caller_is_listed(JNIEnv *env) {
    env->PushLocalFrame(8);
    bool listed = false;
    jclass binder = env->FindClass("android/os/Binder");
    jclass thread = env->FindClass("android/app/ActivityThread");
    jclass context = env->FindClass("android/content/Context");
    jclass manager = env->FindClass("android/content/pm/PackageManager");
    jint uid = env->CallStaticIntMethod(binder, env->GetStaticMethodID(binder, "getCallingUid", "()I"));
    jobject app = env->CallStaticObjectMethod(
        thread, env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;"));
    jobject pm = app ? env->CallObjectMethod(app, env->GetMethodID(context, "getPackageManager",
                                                                   "()Landroid/content/pm/PackageManager;"))
                     : nullptr;
    auto name = pm ? static_cast<jstring>(env->CallObjectMethod(
                         pm, env->GetMethodID(manager, "getNameForUid", "(I)Ljava/lang/String;"), uid))
                   : nullptr;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    } else if (name) {
        const char *package = env->GetStringUTFChars(name, nullptr);
        listed = package && is_listed(soter_config, "soter_sign", package);
        if (package) env->ReleaseStringUTFChars(name, package);
    }
    env->PopLocalFrame(nullptr);
    return listed;
}

void transact(JNIEnv *env, jobject self, jint code, jobject request, jobject reply, jint flags) {
    if (code == kFinishSign && caller_is_listed(env)) {
        __android_log_print(ANDROID_LOG_INFO, "FpFixes", "sign call refused");
        env->ThrowNew(env->FindClass("android/os/RemoteException"), "no prompt");
        return;
    }
    orig_transact(env, self, code, request, reply, flags);
}

struct Watch {
    int pid;
    bool lock_cpu;
    bool preempt_status;
    bool compile;
};

class FpFixes : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        api_ = api;
        env_ = env;
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        char config[4096];
        const char *process = args->nice_name ? env_->GetStringUTFChars(args->nice_name, nullptr) : nullptr;
        if (process && read_config(config, sizeof(config))) {
            tidy_ids_ = is_listed(config, "mount_ids", process);
            Watch watch{
                getpid(),
                is_listed(config, "cpu_lock", process),
                is_listed(config, "status_preempt", process),
                is_listed(config, "full_compile", process),
            };
            if (watch.lock_cpu || watch.preempt_status || watch.compile) start_watch(watch);
            const char *writes = values_of(config, "isolated_writes");
            if (writes && args->uid % 100000 >= 90000) balance_writes(atoi(writes));
            refuse_sign_ = strcmp(process, kSoterProcess) == 0 && values_of(config, "soter_sign");
            if (refuse_sign_) strlcpy(soter_config, config, sizeof(soter_config));
        }
        if (process) env_->ReleaseStringUTFChars(args->nice_name, process);
        if (tidy_ids_) tidy_.hold([this](int fd) { return api_->exemptFd(fd); });
        else if (!refuse_sign_) api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (refuse_sign_ && hook_transact()) return;
        if (tidy_ids_) tidy_.release();
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

    void preServerSpecialize(zygisk::ServerSpecializeArgs *) override {
        api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

private:
    bool read_config(char *buf, size_t cap) {
        int dir = api_->getModuleDir();
        if (dir < 0) return false;
        bool ok = read_file(dir, "config.conf", buf, cap) > 0;
        close(dir);
        return ok;
    }

    bool hook_transact() {
        JNINativeMethod method{"transact", "(ILandroid/os/HwParcel;Landroid/os/HwParcel;I)V",
                               reinterpret_cast<void *>(transact)};
        api_->hookJniNativeMethods(env_, "android/os/HwRemoteBinder", &method, 1);
        orig_transact = reinterpret_cast<decltype(orig_transact)>(method.fnPtr);
        __android_log_print(ANDROID_LOG_INFO, "FpFixes", "soter hook %s", orig_transact ? "on" : "failed");
        return orig_transact;
    }

    void start_watch(const Watch &watch) {
        int fd = api_->connectCompanion();
        if (fd < 0) return;
        [[maybe_unused]] ssize_t n = write(fd, &watch, sizeof(watch));
        close(fd);
    }

    zygisk::Api *api_ = nullptr;
    JNIEnv *env_ = nullptr;
    IdTidy tidy_;
    bool tidy_ids_ = false;
    bool refuse_sign_ = false;
};

// Everything below runs in the root companion process.

constexpr int kStartMs = 3000;
constexpr int kPollMs = 1000;

long read_number(const char *dir, const char *name) {
    char path[128], text[32];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return read_file(AT_FDCWD, path, text, sizeof(text)) > 0 ? atol(text) : 0;
}

void write_min_freq(const char *policy, long value) {
    char path[128], text[32];
    snprintf(path, sizeof(path), "%s/scaling_min_freq", policy);
    int len = snprintf(text, sizeof(text), "%ld", value);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    // The kernel refuses writes while a CPU goes on or offline.
    for (int tries = 0; write(fd, text, len) < 0 && errno == EBUSY && tries < 50; ++tries) usleep(2000);
    close(fd);
}

// Holds every CPU cluster at its current ceiling while at least one watch needs it. The request
// is the hardware maximum, which the kernel cuts to the ceiling, so it follows a moving ceiling.
class CpuLock {
public:
    void acquire() {
        pthread_mutex_lock(&mutex_);
        if (count_ == 0) find_policies();
        raise();
        if (users_++ == 0) __android_log_print(ANDROID_LOG_INFO, "FpFixes", "cpu lock on, %d policies", count_);
        pthread_mutex_unlock(&mutex_);
    }

    // The system's power service writes to the same file and can undo the lock.
    void refresh() {
        pthread_mutex_lock(&mutex_);
        raise();
        pthread_mutex_unlock(&mutex_);
    }

    void release() {
        pthread_mutex_lock(&mutex_);
        if (--users_ == 0) {
            find_floors();
            for (int i = 0; i < count_; ++i) {
                write_min_freq(policies_[i].dir, policies_[i].floor);
                __android_log_print(ANDROID_LOG_INFO, "FpFixes", "cpu lock off, %s min %ld kHz",
                                    strrchr(policies_[i].dir, '/') + 1, policies_[i].floor);
            }
        }
        pthread_mutex_unlock(&mutex_);
    }

private:
    struct Policy {
        char dir[64];
        long floor;  // the system's last known value of scaling_min_freq, 0 for none
    };

    void find_policies() {
        glob_t found{};
        if (glob("/sys/devices/system/cpu/cpufreq/policy*", 0, nullptr, &found) != 0) return;
        for (size_t i = 0; i < found.gl_pathc && count_ < kMaxPolicies; ++i) {
            strlcpy(policies_[count_++].dir, found.gl_pathv[i], sizeof(policies_[0].dir));
        }
        globfree(&found);
    }

    // A minimum below the ceiling means that our request is not in place, so the system wrote
    // the file last. Reads show the highest request of all sources, and a boost can hide the
    // value in the file. Clear the file for a moment: only a minimum that falls was in it.
    void find_floors() {
        long before[kMaxPolicies];
        bool any = false;
        for (int i = 0; i < count_; ++i) {
            const char *dir = policies_[i].dir;
            long max = read_number(dir, "scaling_max_freq");
            before[i] = read_number(dir, "scaling_min_freq");
            // Read the ceiling twice, since it can move in between.
            if (before[i] >= max || before[i] >= read_number(dir, "scaling_max_freq")) before[i] = 0;
            if (before[i] <= 0) continue;
            write_min_freq(dir, 0);
            any = true;
        }
        if (!any) return;
        usleep(kSettleUs);
        for (int i = 0; i < count_; ++i) {
            Policy &policy = policies_[i];
            if (before[i] <= 0) continue;
            long after = read_number(policy.dir, "scaling_min_freq");
            // At the ceiling it may only have been cut by a ceiling that dropped meanwhile.
            bool fell = after > 0 && after < before[i] && after < read_number(policy.dir, "scaling_max_freq");
            if (fell) policy.floor = before[i];
            else if (before[i] < policy.floor) policy.floor = 0;
        }
    }

    void raise() {
        find_floors();
        for (int i = 0; i < count_; ++i) {
            long max = read_number(policies_[i].dir, "cpuinfo_max_freq");
            if (max > 0) write_min_freq(policies_[i].dir, max);
        }
        usleep(kSettleUs);
    }

    static constexpr int kMaxPolicies = 16;
    static constexpr int kSettleUs = 20000;  // the kernel applies writes from a workqueue
    pthread_mutex_t mutex_ = PTHREAD_MUTEX_INITIALIZER;
    Policy policies_[kMaxPolicies]{};
    int count_ = 0;
    int users_ = 0;
};

CpuLock cpu_lock;

// Luna hammers /sys/fs/selinux/status from two threads pinned to CPU 0 and CPU 1, expecting
// mutex_lock(&selinux_state.status_lock) to enter the slow path. On fast cores the critical
// section is ~30 ns, so the kernel's 250 Hz tick often misses it for the whole 800 ms window
// and the lock never enters the waiter avalanche. A 5 kHz, 2 us SCHED_FIFO pulse on CPU 0
// (< 1% CPU) raises the hit rate ~20x without touching the kernel or other detectors.
class StatusPreempt {
public:
    void acquire() {
        pthread_mutex_lock(&mutex_);
        if (users_++ == 0) {
            __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
            int rc = pthread_create(&thread_, nullptr, run, this);
            if (rc == 0) {
                active_ = true;
                __android_log_print(ANDROID_LOG_INFO, "FpFixes", "status preempt on");
            } else {
                __android_log_print(ANDROID_LOG_WARN, "FpFixes", "status preempt start failed: %d", rc);
            }
        }
        pthread_mutex_unlock(&mutex_);
    }

    void release() {
        pthread_mutex_lock(&mutex_);
        if (--users_ == 0 && active_) {
            __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
            pthread_join(thread_, nullptr);
            active_ = false;
            __android_log_print(ANDROID_LOG_INFO, "FpFixes", "status preempt off");
        }
        pthread_mutex_unlock(&mutex_);
    }

private:
    static void *run(void *arg) {
        auto *self = static_cast<StatusPreempt *>(arg);
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(0, &set);
        sched_setaffinity(0, sizeof(set), &set);

        sched_param sp{};
        sp.sched_priority = 1;
        if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
            __android_log_print(ANDROID_LOG_WARN, "FpFixes", "status preempt SCHED_FIFO failed: %d", errno);
        }

        timespec sleep_ts{0, kPeriodNs};
        while (!__atomic_load_n(&self->stop_, __ATOMIC_ACQUIRE)) {
            nanosleep(&sleep_ts, nullptr);
            if (__atomic_load_n(&self->stop_, __ATOMIC_ACQUIRE)) break;
            timespec start{}, now{};
            clock_gettime(CLOCK_MONOTONIC, &start);
            do {
                asm volatile("yield" ::: "memory");
                clock_gettime(CLOCK_MONOTONIC, &now);
            } while (static_cast<long long>(now.tv_sec - start.tv_sec) * 1000000000LL +
                     (now.tv_nsec - start.tv_nsec) < kHoldNs);
        }
        return nullptr;
    }

    static constexpr long kPeriodNs = 200000;   // 200 us (5 kHz)
    static constexpr long long kHoldNs = 2000;  // 2 us hold (< 1% CPU on CPU 0)
    pthread_mutex_t mutex_ = PTHREAD_MUTEX_INITIALIZER;
    pthread_t thread_{};
    bool active_ = false;
    bool stop_ = false;
    int users_ = 0;
};

StatusPreempt status_preempt;

bool in_foreground(int pid) {
    char path[64], cpuset[64];
    snprintf(path, sizeof(path), "/proc/%d/cpuset", pid);
    return read_file(AT_FDCWD, path, cpuset, sizeof(cpuset)) > 0 && strcmp(cpuset, "/top-app\n") == 0;
}

// Follows one app until it exits. The start counts as foreground, since the first checks run then.
void *follow(void *arg) {
    Watch watch = *static_cast<Watch *>(arg);
    free(arg);
    int fd = static_cast<int>(syscall(__NR_pidfd_open, watch.pid, 0));
    if (fd < 0) return nullptr;
    pollfd exit{fd, POLLIN, 0};
    bool active = watch.lock_cpu || watch.preempt_status;
    bool locked = watch.lock_cpu;
    bool preempting = watch.preempt_status;
    if (preempting) status_preempt.acquire();
    if (locked) cpu_lock.acquire();
    int start_polls = kStartMs / kPollMs;
    while (TEMP_FAILURE_RETRY(poll(&exit, 1, active ? kPollMs : -1)) == 0) {
        if (start_polls > 0) --start_polls;
        bool foreground = start_polls > 0 || in_foreground(watch.pid);
        if (watch.preempt_status && foreground != preempting) {
            preempting = foreground;
            if (preempting) status_preempt.acquire();
            else status_preempt.release();
        }
        if (watch.lock_cpu) {
            if (foreground && locked) cpu_lock.refresh();
            else if (foreground != locked) {
                locked = foreground;
                if (locked) cpu_lock.acquire();
                else cpu_lock.release();
            }
        }
    }
    if (preempting) status_preempt.release();
    if (locked) cpu_lock.release();
    close(fd);
    // An app update drops the compiled code, so look again whenever the app is closed.
    if (watch.compile) system("sh /data/adb/modules/fp_fixes/ctl.sh compile >/dev/null 2>&1");
    return nullptr;
}

void companion(int client) {
    auto *watch = static_cast<Watch *>(malloc(sizeof(Watch)));
    pthread_t thread;
    if (TEMP_FAILURE_RETRY(read(client, watch, sizeof(*watch))) == sizeof(*watch) &&
        pthread_create(&thread, nullptr, follow, watch) == 0) {
        pthread_detach(thread);
    } else {
        free(watch);
    }
}

}  // namespace

REGISTER_ZYGISK_MODULE(FpFixes)
REGISTER_ZYGISK_COMPANION(companion)
