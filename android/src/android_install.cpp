// The in-app data installer (see android_install.h).
//
// Flow: the player taps "Elegir imagen ISO", the activity opens the system file
// picker (Java, MainActivity) and hands back a read-only file descriptor; a
// worker thread extracts the game partition with android_disc.cpp and then runs
// the port's own cooker on the embedded Python. Everything lands in
// /storage/emulated/0/LumaGalaxy, which the Windows version can also read.
#include "android_install.h"

#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>

#include "android_disc.h"
#include "android_python.h"
#include "android_touch.h"
#include "port/port.h"

namespace {

android_app* sApp = nullptr;
std::string sDataRoot, sGameDir, sLogDir, sPrivateRoot, sSharedRoot;
std::string sPythonHome, sCookDir;

std::atomic<bool> sScreen{false};
std::atomic<bool> sFinished{false};
std::atomic<bool> sQuit{false};
std::atomic<int> sPage{kInstallerWelcome};
std::atomic<int> sPercent{-1};
std::atomic<bool> sAccess{false};
std::atomic<unsigned> sRev{1};
std::mutex sTextLock;
std::string sStatus, sDetail;

bool sHasShared = true;
bool sAskPermission = false;

// Extraction progress, written by the worker, read by the screen.
std::atomic<uint64_t> sBytesDone{0};
std::atomic<uint64_t> sBytesTotal{0};

// Worker
enum WorkerState { kIdle = 0, kPreparing = 1, kExtracting = 2, kCooking = 3, kDone = 4, kFailed = 5 };

// While the port's performance is being checked, the phone does not read the
// ISO: the screen asks for the `game` folder cooked on the PC and starts the
// game as soon as it is there. Set to true to bring the on-device installer
// (ISO picker, extraction and conversion) back.
constexpr bool kInstallFromPhone = false;
std::atomic<int> sWorker{kIdle};
std::atomic<int> sCookerState{0};  // 0 none, 1 extracting, 2 ready, 3 failed
std::atomic<bool> sThreadRunning{false};
pthread_t sThread;
std::string sCookStatus, sCookProgress, sCookLog;

// ---------------------------------------------------------------------------
// JNI into MainActivity
//
// The installer runs on the native_app_glue thread, not on the Java main
// thread: activity->env is only valid on the thread that created the
// activity, and using it from here corrupts the VM (it shows up as the app
// closing when a button is pressed). Attach this thread once and keep its
// own env.
// ---------------------------------------------------------------------------
JNIEnv* Env() {
    static thread_local JNIEnv* attached = nullptr;
    if (attached) return attached;
    if (!sApp || !sApp->activity || !sApp->activity->vm) return nullptr;
    JNIEnv* env = nullptr;
    const jint status = sApp->activity->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (sApp->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    } else if (status != JNI_OK) {
        return nullptr;
    }
    attached = env;
    return env;
}
jobject Activity() {
    return sApp && sApp->activity ? sApp->activity->clazz : nullptr;
}
void ClearException(JNIEnv* env) {
    if (env->ExceptionCheck()) env->ExceptionClear();
}

bool CallBool(const char* name) {
    JNIEnv* env = Env();
    jobject activity = Activity();
    if (!env || !activity) return false;
    jclass cls = env->GetObjectClass(activity);
    if (!cls) return false;
    jmethodID method = env->GetMethodID(cls, name, "()Z");
    bool result = false;
    if (method) result = env->CallBooleanMethod(activity, method) == JNI_TRUE;
    ClearException(env);
    env->DeleteLocalRef(cls);
    return result;
}

int CallInt(const char* name) {
    JNIEnv* env = Env();
    jobject activity = Activity();
    if (!env || !activity) return -1;
    jclass cls = env->GetObjectClass(activity);
    if (!cls) return -1;
    jmethodID method = env->GetMethodID(cls, name, "()I");
    int result = -1;
    if (method) result = env->CallIntMethod(activity, method);
    ClearException(env);
    env->DeleteLocalRef(cls);
    return result;
}

std::string CallString(const char* name) {
    JNIEnv* env = Env();
    jobject activity = Activity();
    if (!env || !activity) return std::string();
    jclass cls = env->GetObjectClass(activity);
    if (!cls) return std::string();
    jmethodID method = env->GetMethodID(cls, name, "()Ljava/lang/String;");
    std::string result;
    if (method) {
        jstring value = static_cast<jstring>(env->CallObjectMethod(activity, method));
        if (value) {
            const char* utf = env->GetStringUTFChars(value, nullptr);
            if (utf) {
                result = utf;
                env->ReleaseStringUTFChars(value, utf);
            }
            env->DeleteLocalRef(value);
        }
    }
    ClearException(env);
    env->DeleteLocalRef(cls);
    return result;
}

void CallVoid(const char* name) {
    JNIEnv* env = Env();
    jobject activity = Activity();
    if (!env || !activity) return;
    jclass cls = env->GetObjectClass(activity);
    if (!cls) return;
    jmethodID method = env->GetMethodID(cls, name, "()V");
    if (method) env->CallVoidMethod(activity, method);
    ClearException(env);
    env->DeleteLocalRef(cls);
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
std::string Join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

bool MakeDirs(const std::string& path) {
    if (path.empty()) return false;
    std::string partial;
    for (size_t i = 0; i < path.size(); i++) {
        partial.push_back(path[i]);
        if (path[i] != '/' || i + 1 == path.size()) continue;
        if (partial == "/") continue;
        if (mkdir(partial.c_str(), 0777) != 0 && errno != EEXIST) return false;
    }
    if (mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) return false;
    return true;
}

bool HasFile(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

void RemoveTree(const std::string& path) {
    // The installer only ever deletes its own work folder, whose contents are
    // a few levels deep (disc/sys, disc/files/...). A walk with a depth limit
    // is enough and needs no cleverness.
    struct Walker {
        static void Run(const std::string& dir, int depth) {
            if (depth > 8) return;
            DIR* d = opendir(dir.c_str());
            if (!d) return;
            struct dirent* e;
            while ((e = readdir(d)) != nullptr) {
                if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
                const std::string child = Join(dir, e->d_name);
                struct stat st;
                if (lstat(child.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                    Run(child, depth + 1);
                } else {
                    unlink(child.c_str());
                }
            }
            closedir(d);
            rmdir(dir.c_str());
        }
    };
    Walker::Run(path, 0);
}

uint64_t FreeBytes(const std::string& path) {
    struct statvfs vfs;
    if (statvfs(path.c_str(), &vfs) != 0) return 0;
    return uint64_t(vfs.f_bavail) * uint64_t(vfs.f_frsize);
}

bool Writable(const std::string& path) {
    if (!MakeDirs(path)) return false;
    const std::string probe = Join(path, ".luma-probe");
    const int fd = open(probe.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    close(fd);
    unlink(probe.c_str());
    return true;
}

// ---------------------------------------------------------------------------
// Screen state
// ---------------------------------------------------------------------------
void SetText(const std::string& status, const std::string& detail) {
    {
        std::lock_guard<std::mutex> lock(sTextLock);
        sStatus = status;
        sDetail = detail;
    }
    sRev.fetch_add(1);
}

void SetPage(int page) {
    sPage.store(page);
    sRev.fetch_add(1);
}

void SetStatusAndPage(int page, const std::string& status, const std::string& detail, int percent) {
    SetText(status, detail);
    sPercent.store(percent);
    SetPage(page);
}

std::string ReadSmallFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return std::string();
    std::string out;
    char buffer[512];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) out.append(buffer, n);
    fclose(f);
    return out;
}

bool WriteSmallFile(const std::string& path, const std::string& text) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    return ok;
}

std::string Trim(std::string text) {
    while (!text.empty() &&
           (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
    return text;
}

// Last non-empty line of a text file, trimmed to something a phone screen can
// show. If the cooker dies without writing its status file, its own log still
// says why, and the error page can repeat it.
std::string LastLogLine(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return std::string();
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, size > 8192 ? size - 8192 : 0, SEEK_SET);
    std::string data;
    char buffer[1024];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) data.append(buffer, n);
    fclose(f);
    while (!data.empty() &&
           (data.back() == '\n' || data.back() == '\r' || data.back() == ' '))
        data.pop_back();
    const size_t nl = data.find_last_of('\n');
    if (nl != std::string::npos) data.erase(0, nl + 1);
    if (data.size() > 240) data = "..." + data.substr(data.size() - 240);
    return data;
}

void UseRoot(const std::string& root) {
    std::lock_guard<std::mutex> lock(sTextLock);
    sDataRoot = root;
    sGameDir = Join(sDataRoot, "game");
    sLogDir = Join(sDataRoot, "logs");
    MakeDirs(sLogDir);
    sCookStatus = Join(sLogDir, "cook-status");
    sCookProgress = Join(sLogDir, "cook-progress");
    sCookLog = Join(sLogDir, "cook.log");
}

// ---------------------------------------------------------------------------
// The conversion thread
// ---------------------------------------------------------------------------
struct Job {
    int fd;
    int64_t size;
};

void* WorkerMain(void* arg) {
    Job* job = static_cast<Job*>(arg);
    const std::string work = Join(sDataRoot, "rom/_install");
    const std::string marker = Join(work, ".extracted");
    std::string error;

    // A failed conversion keeps the extracted disc, so a retry does not read
    // the ISO again (four minutes on a phone). The marker says whether the
    // folder really came from the image the player has just picked.
    const std::string stamp = "v2 " + std::to_string(static_cast<long long>(job->size));
    const bool reuse = HasFile(Join(work, "sys/fst.bin")) &&
                       HasFile(Join(work, "sys/main.dol")) &&
                       Trim(ReadSmallFile(marker)) == stamp;
    if (!reuse) {
        RemoveTree(work);
        if (!MakeDirs(work)) error = "No se pudo crear la carpeta de trabajo.";
    }

    // The activity extracts the interpreter and the cooker scripts; wait for
    // it without blocking the screen.
    if (error.empty()) {
        sWorker.store(kPreparing);
        SetText("Preparando el conversor",
                "Copiando el intérprete de Python y las herramientas al teléfono. Solo ocurre la "
                "primera vez.");
        sPercent.store(-1);
        // The activity copies the interpreter and the cooker scripts on its own
        // thread, and the screen's tick reads its state (1 unpacking, 2 ready,
        // 3 failed). Waiting for "not 1" was wrong: at this point the state is
        // still 0, so it fell through and reported a failure straight away.
        const uint64_t deadline = port_host_time_ns() / 1000000 + 15 * 60 * 1000;
        while (sCookerState.load() < 2) {
            if (port_host_time_ns() / 1000000 > deadline) break;
            port_host_sleep_ns(150 * 1000000LL);
        }
        if (sCookerState.load() != 2) {
            const std::string why = CallString("installCookerError");
            error = "No se pudieron preparar las herramientas de conversión.";
            if (!why.empty()) error += " (" + why + ")";
        }
    }

    // Check the interpreter before reading the disc: a broken Python costs
    // seconds here instead of four minutes of extraction.
    if (error.empty()) {
        std::string pythonError;
        if (!android_python_selftest(sPythonHome, Join(sLogDir, "python-selftest.log"), &pythonError)) {
            error = "El conversor de Python no arranca en este teléfono. " + pythonError;
        }
    }

    if (error.empty() && reuse) {
        port_log("[install] reusing the disc extracted in the previous attempt");
        sWorker.store(kExtracting);
        SetText("Preparando los archivos del juego",
                "La imagen ya estaba extraída de un intento anterior; no hace falta volver a leer "
                "la ISO.");
        sPercent.store(59);
    } else if (error.empty()) {
        sWorker.store(kExtracting);
        SetText("Extrayendo la imagen del disco",
                "Leyendo tu copia de Super Mario Galaxy. No cierres la aplicación ni bloquees la "
                "pantalla.");
        sPercent.store(0);
        error = disc::ExtractGamePartition(
            job->fd, job->size, work,
            [](uint64_t done, uint64_t total) {
                sBytesDone.store(done);
                sBytesTotal.store(total);
                if (total > 0) sPercent.store(int(59.0 * double(done) / double(total)));
            },
            nullptr);
        if (error.empty() && !HasFile(Join(work, "sys/fst.bin"))) {
            error = "La imagen no contiene los archivos del juego (¿es la versión correcta?).";
        }
        if (error.empty()) WriteSmallFile(marker, stamp);
    }
    close(job->fd);

    const std::string staging = sGameDir + ".new";
    if (error.empty()) {
        // Convert into a staging folder and move it into place at the end, so
        // a failure never leaves a half-converted `game` behind.
        RemoveTree(staging);
        sWorker.store(kCooking);
        SetText("Convirtiendo los archivos del juego",
                "Preparando texturas, modelos y sonido. Puede tardar varios minutos; no cierres la "
                "aplicación.");
        sPercent.store(60);
        unlink(sCookStatus.c_str());
        unlink(sCookProgress.c_str());
        port_log("[install] cooking %s (free %llu MB)", work.c_str(),
                 static_cast<unsigned long long>(FreeBytes(sDataRoot) / (1024 * 1024)));
        std::string pythonError;
        const bool ran = android_python_cook(sPythonHome, Join(sCookDir, "android_entry.py"), work, staging,
                                             sCookStatus, sCookProgress, sCookLog, &pythonError);
        const std::string result = ReadSmallFile(sCookStatus);
        const std::string logTail = LastLogLine(sCookLog);
        port_log("[install] cook finished: ran=%d status='%s' log='%s'", ran ? 1 : 0,
                 result.c_str(), logTail.c_str());
        if (!ran) {
            error = pythonError.empty() ? "El conversor no arrancó (mira logs/cook.log)." : pythonError;
        } else if (result.rfind("OK", 0) == 0) {
            error.clear();
        } else if (result.rfind("ERROR", 0) == 0) {
            error = "El conversor no terminó: " + result.substr(6);
            if (!logTail.empty()) error += " Último mensaje: " + logTail;
        } else {
            error = "El conversor no terminó (mira logs/cook.log).";
            if (!logTail.empty()) error += " Último mensaje: " + logTail;
        }
        if (error.empty() && !HasFile(Join(staging, "sys/fst.bin"))) {
            error = "La conversión no dejó los archivos del juego en game/sys.";
        }
        if (error.empty()) {
            RemoveTree(sGameDir);
            if (rename(staging.c_str(), sGameDir.c_str()) != 0) {
                error = "No se pudieron mover los archivos del juego a su carpeta.";
            }
        }
        if (!error.empty()) RemoveTree(staging);
    }

    if (error.empty()) {
        RemoveTree(work);
        if (!HasFile(Join(sGameDir, "sys/fst.bin"))) {
            error = "La conversión no dejó los archivos del juego en game/sys.";
        }
    }
    if (error.empty()) {
        sPercent.store(100);
        sWorker.store(kDone);
        SetStatusAndPage(kInstallerDone, "Listo",
                         "Los archivos del juego están instalados en LumaGalaxy/game. Pulsa «Jugar» "
                         "para empezar.",
                         100);
    } else {
        sWorker.store(kFailed);
        // Keep `work` (the extracted disc) for a retry: the next attempt then
        // skips the four-minute extraction. It is removed once the cook works.
        SetStatusAndPage(kInstallerError, "No se pudo instalar el juego", error, -1);
    }

    delete job;
    sThreadRunning.store(false);
    return nullptr;
}

bool StartConversion(int fd, int64_t size) {
    if (sThreadRunning) return false;
    Job* job = new Job{fd, size};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // CPython needs a normal desktop-sized C stack; Android's default is 1 MB.
    pthread_attr_setstacksize(&attr, 32u * 1024 * 1024);
    const int rc = pthread_create(&sThread, &attr, WorkerMain, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        close(fd);
        delete job;
        return false;
    }
    pthread_detach(sThread);
    sThreadRunning = true;
    return true;
}

// ---------------------------------------------------------------------------
// Picking and ticking (activity thread)
// ---------------------------------------------------------------------------
void ShowError(const char* status, const std::string& detail) {
    SetStatusAndPage(kInstallerError, status, detail, -1);
}

void PollPicker() {
    // Only the busy page is waiting for the player's answer.
    if (sPage.load() != kInstallerBusy) return;
    const int state = CallInt("installPickState");
    if (state == 0 || state == 1) return;  // idle or the picker is up
    if (state < 0) {
        ShowError("No se pudo abrir el selector de archivos",
                  "Vuelve a intentarlo. Si sigue fallando, usa «Usar almacenamiento privado» y "
                  "elige la imagen desde el explorador de archivos.");
        return;
    }

    if (state == 2) {
        const int fd = CallInt("installTakePickedFd");
        const std::string name = CallString("installPickedName");
        CallVoid("installResetPick");
        if (fd < 0) {
            ShowError("No se pudo abrir el archivo", "El sistema no dio acceso al archivo elegido.");
            return;
        }
        struct stat st;
        const int64_t size = fstat(fd, &st) == 0 ? int64_t(st.st_size) : 0;
        char code[8] = {};
        const disc::Format format = disc::Identify(fd, size, code);
        if (format != disc::Format::Iso) {
            close(fd);
            ShowError("Esa imagen no se puede usar en el teléfono",
                      format == disc::Format::Wbfs
                          ? "El archivo es una imagen WBFS. Conviértelo a ISO (por ejemplo con "
                            "WiiBackupManager) y vuelve a intentarlo, o usa el instalador de la "
                            "versión de Windows."
                          : "Elige una copia de Super Mario Galaxy en formato ISO. Los formatos "
                            "comprimidos (RVZ, WIA, GCZ, CISO) se extraen con la versión de Windows.");
            return;
        }
        if (strncmp(code, "RMG", 3) != 0) {
            close(fd);
            ShowError("Esa imagen no es Super Mario Galaxy",
                      std::string("La imagen contiene el juego «") + code +
                          "». Elige una copia de Super Mario Galaxy.");
            return;
        }
        const uint64_t free = FreeBytes(sDataRoot);
        const uint64_t needed = 10ull * 1024 * 1024 * 1024;
        if (free != 0 && free < needed) {
            close(fd);
            ShowError("No hay espacio suficiente",
                      "La instalación necesita unos 10 GB libres en el almacenamiento. Libera espacio "
                      "y vuelve a intentarlo.");
            return;
        }
        SetStatusAndPage(kInstallerBusy, "Preparando la instalación",
                         "Copiando el intérprete de Python y las herramientas al teléfono...", -1);
        sWorker.store(kPreparing);
        sCookerState.store(0);
        if (!CallBool("installPrepareCooker")) {
            close(fd);
            ShowError("Faltan las herramientas de conversión",
                      "El APK no contiene el conversor (assets/cook y assets/python314.zip). "
                      "Reinstala la aplicación.");
            return;
        }
        sPythonHome = CallString("installPythonHome");
        sCookDir = CallString("installCookDir");
        if (sPythonHome.empty() || sCookDir.empty()) {
            close(fd);
            ShowError("Faltan las herramientas de conversión",
                      "El teléfono no pudo preparar el intérprete de Python. Reinstala la aplicación.");
            return;
        }
        if (!StartConversion(fd, size)) {
            ShowError("No se pudo iniciar la conversión",
                      "El teléfono no pudo crear el proceso de conversión.");
            return;
        }
        return;
    }

    if (state == 3) {
        CallVoid("installResetPick");
        SetText(std::string(), std::string());
        sPercent.store(-1);
        SetPage(kInstallerWelcome);
        return;
    }
    if (state == 4) {
        const std::string message = CallString("installPickError");
        CallVoid("installResetPick");
        ShowError("No se pudo abrir el archivo", message.empty() ? "El selector de archivos falló." : message);
    }
}

void PollProgress() {
    static uint64_t lastCheck = 0;
    const uint64_t now = uint64_t(port_host_time_ns() / 1000000);
    if (now - lastCheck < 250) return;
    lastCheck = now;

    if (sWorker.load() == kCooking) {
        const std::string progress = ReadSmallFile(sCookProgress);
        unsigned done = 0, total = 0;
        if (sscanf(progress.c_str(), "%u %u", &done, &total) == 2 && total > 0) {
            const int percent = 60 + int(39.0 * double(done) / double(total));
            if (percent > sPercent.load()) sPercent.store(percent);
        }
    }
}

void RefreshAccess() {
    const bool access = CallBool("installHasAllFiles");
    sAccess.store(access);
    if (sPage.load() == kInstallerPermission && access) {
        if (!sHasShared) {
            sHasShared = true;
            UseRoot(sSharedRoot);
        }
        SetPage(kInstallerWelcome);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------
void android_install_init(android_app* app, const char* privateRoot) {
    sApp = app;
    sPrivateRoot = privateRoot ? privateRoot : "";

    sSharedRoot = CallString("installSharedRoot");
    if (sSharedRoot.empty()) sSharedRoot = sPrivateRoot;
    sAccess.store(CallBool("installHasAllFiles"));
    sAskPermission = !sAccess.load();

    sHasShared = sAccess.load() && Writable(sSharedRoot);
    UseRoot(sHasShared ? sSharedRoot : sPrivateRoot);
    MakeDirs(sDataRoot);

    port_log("[install] data=%s (shared=%d, access=%d)", sDataRoot.c_str(), sHasShared ? 1 : 0,
             sAccess.load() ? 1 : 0);
}

const char* android_install_data_root(void) {
    return sDataRoot.c_str();
}
const char* android_install_game_dir(void) {
    return sGameDir.c_str();
}
const char* android_install_save_dir(void) {
    static std::string save;
    save = Join(sDataRoot, "saves");
    return save.c_str();
}
const char* android_install_log_dir(void) {
    return sLogDir.c_str();
}

bool android_install_screen_active(void) {
    return sScreen.load();
}

void android_install_ui(InstallerUi* out) {
    if (!out) return;
    out->page = sPage.load();
    out->percent = sPercent.load();
    out->rev = sRev.load();
    std::string dataRoot, gameDir;
    {
        std::lock_guard<std::mutex> lock(sTextLock);
        dataRoot = sDataRoot;
        gameDir = sGameDir;
        snprintf(out->title, sizeof out->title, "%s", "DATOS DEL JUEGO");
        snprintf(out->status, sizeof out->status, "%s", sStatus.c_str());
        snprintf(out->detail, sizeof out->detail, "%s", sDetail.c_str());
    }
    if (out->page == kInstallerWelcome && out->status[0] == 0) {
        snprintf(out->status, sizeof out->status, "%s", "Faltan los archivos del juego");
        if (kInstallFromPhone) {
            snprintf(out->detail, sizeof out->detail, "%s",
                     "Elige tu copia de Super Mario Galaxy en formato ISO. La aplicación la lee en el "
                     "propio teléfono, extrae los archivos y los convierte: no se descarga nada ni se "
                     "incluye ningún archivo de Nintendo.\n\n"
                     "Necesitas unos 10 GB libres. Al terminar quedan en /storage/emulated/0/LumaGalaxy, "
                     "una carpeta visible desde el explorador de archivos.");
        } else {
            snprintf(out->detail, sizeof out->detail,
                     "Por ahora los datos se preparan en el PC.\n\n"
                     "1. Ejecuta el instalador de Luma Galaxy con tu ISO (o usa la carpeta build\\game "
                     "ya convertida).\n"
                     "2. Copia la carpeta game completa dentro de:\n%s\n"
                     "Debe quedar %s/sys/fst.bin.\n\n"
                     "Por USB/MTP, o con:\nadb push build\\game %s/\n\n"
                     "Cuando termine la copia, pulsa «Ya la copié».",
                     dataRoot.c_str(), gameDir.c_str(), dataRoot.c_str());
        }
    }
    if (out->page == kInstallerPermission && out->status[0] == 0) {
        snprintf(out->status, sizeof out->status, "%s", "Falta el permiso de archivos");
        snprintf(out->detail, sizeof out->detail, "%s",
                 "Para instalar el juego en /storage/emulated/0/LumaGalaxy, Android necesita el "
                 "permiso «Acceso a todos los archivos». Pulsa «Abrir ajustes», actívalo para Luma "
                 "Galaxy y vuelve a la aplicación.");
    }
}

void android_install_tick(void) {
    if (!sScreen.load()) return;
    RefreshAccess();
    if (sPage.load() == kInstallerWelcome && sAskPermission && !sAccess.load() && !sHasShared) {
        SetPage(kInstallerPermission);
    }

    if (sWorker.load() == kPreparing && sCookerState.load() < 2) {
        const int state = CallInt("installCookerState");
        if (state > 0) sCookerState.store(state);
    }

    // The picker's answer arrives on the activity thread: look at it here, or
    // the screen would wait forever after the player chooses the ISO.
    PollPicker();

    if (sPage.load() == kInstallerBusy) PollProgress();
}

// ---------------------------------------------------------------------------
// Layout and labels (shared by the drawing and the hit test)
// ---------------------------------------------------------------------------
void android_install_labels(int page, const char** labels, int maxLabels) {
    static const char* const kWelcome[] = {"Elegir imagen ISO", "Salir"};
    static const char* const kWelcomeCopy[] = {"Ya la copié", "Salir"};
    static const char* const kPermission[] = {"Abrir ajustes", "Usar almacenamiento privado", "Salir"};
    static const char* const kError[] = {"Volver", "Salir"};
    static const char* const kDone[] = {"Jugar"};
    const char* const* list = nullptr;
    int count = 0;
    switch (page) {
    case kInstallerWelcome:
        list = kInstallFromPhone ? kWelcome : kWelcomeCopy;
        count = 2;
        break;
    case kInstallerPermission: list = kPermission; count = 3; break;
    case kInstallerError: list = kError; count = 2; break;
    case kInstallerDone: list = kDone; count = 1; break;
    default: break;
    }
    for (int i = 0; i < count && i < maxLabels; ++i) labels[i] = list[i];
}

int android_install_layout(int page, float winW, float winH, float* canvasW, float* canvasH,
                           InstallerRect* rects, int maxRects) {
    const float height = 720.0f;
    float width = (winW > 0.0f && winH > 0.0f) ? height * winW / winH : 1280.0f;
    if (width < 720.0f) width = 720.0f;
    if (width > 1680.0f) width = 1680.0f;
    if (canvasW) *canvasW = width;
    if (canvasH) *canvasH = height;

    int count = 0;
    switch (page) {
    case kInstallerWelcome: count = 2; break;
    case kInstallerPermission: count = 3; break;
    case kInstallerError: count = 2; break;
    case kInstallerDone: count = 1; break;
    default: count = 0; break;
    }
    if (!rects) return count;
    if (count > maxRects) count = maxRects;

    const float buttonWidth = fminf(width - 150.0f, 640.0f);
    const float buttonHeight = 74.0f;
    const float gap = 16.0f;
    const float bottom = height - 44.0f;
    for (int i = 0; i < count; i++) {
        const float y1 = bottom - float(count - 1 - i) * (buttonHeight + gap);
        rects[i] = InstallerRect{(width - buttonWidth) * 0.5f, y1 - buttonHeight,
                                 (width + buttonWidth) * 0.5f, y1};
    }
    return count;
}

// ---------------------------------------------------------------------------
// Touch
// ---------------------------------------------------------------------------
void android_install_touch(int action, float x, float y, int winW, int winH) {
    if (action != TOUCH_DOWN) return;
    if (winW <= 0 || winH <= 0) return;

    float canvasW = 720.0f, canvasH = 720.0f;
    InstallerRect rects[4] = {};
    const int count = android_install_layout(sPage.load(), float(winW), float(winH), &canvasW, &canvasH, rects, 4);
    const float scale = float(winH) / canvasH;
    const float offsetX = (float(winW) - canvasW * scale) * 0.5f;
    const float cx = (x - offsetX) / scale;
    const float cy = y / scale;

    for (int i = 0; i < count; i++) {
        if (cx < rects[i].x0 || cx > rects[i].x1 || cy < rects[i].y0 || cy > rects[i].y1) continue;
        port_log("[install] tap page=%d button=%d at %.0f,%.0f (canvas %.0f,%.0f)", sPage.load(), i, cx, cy,
                 canvasW, canvasH);

        switch (sPage.load()) {
        case kInstallerWelcome:
            if (i == 0 && !kInstallFromPhone) {
                // Copy-from-PC mode: no ISO is read on the phone, only check
                // that the cooked folder arrived complete and start the game.
                port_log("[install] checking the copied game in %s", sGameDir.c_str());
                if (HasFile(Join(sGameDir, "sys/fst.bin")) && port_dvd_identify(sGameDir.c_str())) {
                    port_log("[install] copied game looks complete, starting");
                    sPercent.store(100);
                    sWorker.store(kDone);
                    sFinished.store(true);
                } else {
                    ShowError("Todavía no encuentro los archivos del juego",
                              "La aplicación lee " + sGameDir + " y no encuentra ahí un juego "
                              "convertido completo (falta sys/fst.bin o está a medio copiar).\n\n"
                              "Comprueba que dentro de esa carpeta estén las carpetas game/sys y "
                              "game/files, y vuelve a pulsar «Ya la copié». Si estás copiando por "
                              "USB, espera a que el PC termine de copiar antes de pulsar.");
                }
            } else if (i == 0) {
                port_log("[install] opening the file picker");
                CallVoid("pickRom");
                // pickRom() sets its state before it returns; if the activity
                // never saw the call, stay on this page instead of waiting on a
                // picker that will never open.
                if (CallInt("installPickState") >= 1) {
                    SetStatusAndPage(kInstallerBusy, "Elige la imagen de disco",
                                     "En el selector, busca tu copia de Super Mario Galaxy (archivo ISO).",
                                     -1);
                } else {
                    ShowError("No se pudo abrir el selector de archivos",
                              "Vuelve a intentarlo. Si sigue fallando, cierra la aplicación y "
                              "ábrela de nuevo.");
                }
            } else {
                port_log("[install] quit");
                sQuit.store(true);
            }
            return;
        case kInstallerPermission:
            if (i == 0) {
                port_log("[install] opening the all-files settings");
                CallVoid("installRequestAllFiles");
            } else if (i == 1) {
                port_log("[install] using private storage");
                sAskPermission = false;
                sHasShared = false;
                UseRoot(sPrivateRoot);
                SetPage(kInstallerWelcome);
            } else {
                port_log("[install] quit");
                sQuit.store(true);
            }
            return;
        case kInstallerError:
            if (i == 0) {
                SetText(std::string(), std::string());
                sPercent.store(-1);
                SetPage(kInstallerWelcome);
            } else {
                sQuit.store(true);
            }
            return;
        case kInstallerDone:
            sFinished.store(true);
            return;
        default:
            return;
        }
    }
}

// The screen's own loop lives in the host: android_install_run only marks it.
void android_install_run(void) {
    sScreen.store(true);
}

void android_install_stop(void) {
    sScreen.store(false);
}

bool android_install_finished(void) {
    return sFinished.load();
}

bool android_install_quit(void) {
    return sQuit.load();
}
