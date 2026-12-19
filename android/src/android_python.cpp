// Embedded CPython for the on-device conversion (see android_python.h).
//
// Py_InitializeFromConfig wants a `home` that holds the standard library
// (extracted from the APK by the activity); the cooker is then started with
// runpy, exactly like a `python android_entry.py ...` command line.
//
// The interpreter's stdout/stderr are redirected to cook.log before it starts,
// so a failure inside Python is written down even when the script's own log
// file cannot be opened, and every step of the bridge is logged there too.
#include "android_python.h"

#include <Python.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <mutex>
#include <string>
#include <vector>

#include "port/port.h"

namespace {

std::mutex sLock;
bool sInitialized = false;
std::string sInitError;

std::string Join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

// The file is opened in append mode: the native side and the script's own
// `open(log_path, 'a')` then write to the same file without overwriting each
// other's bytes.
void RedirectTo(const std::string& path) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0666);
    if (fd < 0) return;
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
}

void LogLine(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stdout, fmt, args);
    va_end(args);
    fputc('\n', stdout);
    fflush(stdout);
}

// Runs `script` in __main__, leaving the exception (and its traceback) in the
// redirected log. Returns the exception text in `error` when it fails.
bool RunScript(const char* script, std::string* error) {
    PyObject* mainModule = PyImport_AddModule("__main__");
    PyObject* globals = mainModule ? PyModule_GetDict(mainModule) : nullptr;
    if (!globals) {
        *error = "no se pudo crear el módulo __main__";
        return false;
    }
    PyObject* result = PyRun_String(script, Py_file_input, globals, globals);
    if (result) {
        Py_DECREF(result);
        return true;
    }
    std::string what = "error de Python";
    PyObject* exception = PyErr_GetRaisedException();
    if (exception) {
        PyObject* text = PyObject_Str(exception);
        if (text) {
            const char* utf8 = PyUnicode_AsUTF8(text);
            if (utf8 && *utf8) what = utf8;
            Py_DECREF(text);
        }
        // Print the whole traceback into cook.log before clearing it.
        PyErr_SetRaisedException(exception);
        PyErr_Print();
    }
    if (what.size() > 400) what = what.substr(0, 400) + "...";
    *error = what;
    return false;
}

bool Initialize(const std::string& home, std::string* error) {
    if (sInitialized) return true;
    if (!sInitError.empty()) {
        *error = sInitError;
        return false;
    }

    // Python's tempfile needs a writable TMPDIR: Android only sets it from 13.
    const std::string tmp = Join(home, "tmp");
    mkdir(tmp.c_str(), 0777);
    setenv("TMPDIR", tmp.c_str(), 1);
    // Every line of the cook log must reach the card even if the app is killed
    // mid-conversion, and UTF-8 avoids locale surprises with the disc's names.
    setenv("PYTHONUNBUFFERED", "1", 1);
    setenv("PYTHONUTF8", "1", 1);

    LogLine("[native] python home=%s", home.c_str());

    PyStatus status;
    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.parse_argv = 0;
    config.install_signal_handlers = 0;
    // No terminal on the phone: keep the interpreter from opening /dev/tty.
    config.interactive = 0;

    const char* argv[] = {"luma", nullptr};
    status = PyConfig_SetBytesArgv(&config, 1, const_cast<char**>(argv));
    if (PyStatus_Exception(status)) {
        sInitError = status.err_msg ? status.err_msg : "PyConfig_SetBytesArgv";
        PyConfig_Clear(&config);
        *error = sInitError;
        return false;
    }
    status = PyConfig_SetBytesString(&config, &config.home, home.c_str());
    if (PyStatus_Exception(status)) {
        sInitError = status.err_msg ? status.err_msg : "PyConfig_SetBytesString(home)";
        PyConfig_Clear(&config);
        *error = sInitError;
        return false;
    }
    status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) {
        sInitError = status.err_msg ? status.err_msg : "Py_InitializeFromConfig";
        *error = sInitError;
        LogLine("[native] python init failed: %s", sInitError.c_str());
        return false;
    }
    sInitialized = true;
    LogLine("[native] python %s ready", Py_GetVersion());
    PyRun_SimpleString("import sys; print('[native] python sys.path=%r' % (sys.path,))");
    // The interpreter is initialised on this thread, which would keep the GIL
    // for ever; a retry runs the cook on a new worker thread and would then
    // block in PyGILState_Ensure. Drop it here like any embedded host does.
    PyEval_SaveThread();
    return true;
}

// Sets sys.argv to a list of strings created from `args`.
bool SetArgv(const std::vector<std::string>& args, std::string* error) {
    PyObject* argv = PyList_New(0);
    if (!argv) {
        *error = "sin memoria";
        return false;
    }
    for (const std::string& arg : args) {
        PyObject* item = PyUnicode_FromStringAndSize(arg.c_str(), Py_ssize_t(arg.size()));
        if (!item || PyList_Append(argv, item) != 0) {
            Py_XDECREF(item);
            Py_DECREF(argv);
            *error = "no se pudo construir sys.argv";
            return false;
        }
        Py_DECREF(item);
    }
    const int rc = PySys_SetObject("argv", argv);
    Py_DECREF(argv);
    if (rc != 0) {
        *error = "no se pudo asignar sys.argv";
        return false;
    }
    return true;
}

// The cooker's own status file is the screen's answer. If the script returned
// without leaving one (an early return, a killed interpreter, a full card),
// say so here instead of letting the screen fall back to a vague message.
void EnsureStatus(const std::string& statusPath) {
    struct stat st;
    if (stat(statusPath.c_str(), &st) == 0 && st.st_size > 0) return;
    FILE* file = fopen(statusPath.c_str(), "w");
    if (!file) {
        LogLine("[native] cook: no status file and it could not be written");
        return;
    }
    fputs("ERROR el conversor no dejó resultado; revisa logs/cook.log", file);
    fclose(file);
    LogLine("[native] cook: wrote a fallback status");
}

const char kDriver[] = R"PY(
import os, runpy, sys, traceback

_status = sys.argv[4] if len(sys.argv) > 4 else ''

def _answer(text):
    if not _status:
        return
    try:
        with open(_status, 'w', encoding='utf-8') as fh:
            fh.write(text)
    except OSError:
        pass

print('driver: python', sys.version.replace('\n', ' '))
print('driver: argv', sys.argv)
print('driver: cwd', os.getcwd())
print('driver: path', sys.path)
if len(sys.argv) < 2:
    _answer('ERROR el conversor se inició sin argumentos')
    raise SystemExit(3)
try:
    runpy.run_path(sys.argv[1], run_name='__main__')
except SystemExit as exit_error:
    if exit_error.code not in (0, None):
        print('driver: the cook exited with %r' % (exit_error.code,), file=sys.stderr)
        _answer('ERROR el conversor terminó con %r' % (exit_error.code,))
except BaseException:
    traceback.print_exc()
    _answer('ERROR ' + traceback.format_exc().strip().splitlines()[-1][:400])
finally:
    try:
        sys.stdout.flush()
        sys.stderr.flush()
    except BaseException:
        pass

try:
    if _status and os.path.getsize(_status) == 0:
        _answer('ERROR el conversor no dejó resultado (revisa logs/cook.log)')
except OSError:
    pass
)PY";

const char kSelftest[] = R"PY(
import sys

print('selftest: python', sys.version.replace('\n', ' '))
print('selftest: sys.path', sys.path)
missing = []
for name in ('runpy', 'struct', 'zlib', 'argparse', 'concurrent.futures'):
    try:
        __import__(name)
        print('selftest: ok', name)
    except BaseException as import_error:
        missing.append('%s (%s)' % (name, import_error))
        print('selftest: MISSING', name, repr(import_error))
for name in ('ctypes', 'multiprocessing'):
    try:
        __import__(name)
        print('selftest: ok', name)
    except BaseException as import_error:
        print('selftest: optional', name, repr(import_error))
if missing:
    raise RuntimeError('faltan módulos: ' + ', '.join(missing))
print('selftest: ready')
)PY";

}  // namespace

bool android_python_selftest(const std::string& home, const std::string& logPath, std::string* error) {
    std::lock_guard<std::mutex> lock(sLock);
    RedirectTo(logPath);
    LogLine("[native] selftest: home=%s", home.c_str());
    if (!Initialize(home, error)) {
        LogLine("[native] selftest: the interpreter did not start: %s", error->c_str());
        return false;
    }
    PyGILState_STATE gil = PyGILState_Ensure();
    std::string why;
    const bool ok = RunScript(kSelftest, &why);
    PyGILState_Release(gil);
    if (!ok) {
        *error = "El intérprete de Python no tiene lo necesario: " + why;
        LogLine("[native] selftest failed: %s", error->c_str());
        return false;
    }
    LogLine("[native] selftest: ready");
    return true;
}

bool android_python_cook(const std::string& home, const std::string& script, const std::string& discDir,
                         const std::string& outDir, const std::string& statusPath,
                         const std::string& progressPath, const std::string& logPath, std::string* error) {
    std::lock_guard<std::mutex> lock(sLock);
    RedirectTo(logPath);
    LogLine("[native] cook: home=%s", home.c_str());
    LogLine("[native] cook: script=%s (readable=%d)", script.c_str(),
            access(script.c_str(), R_OK) == 0 ? 1 : 0);
    LogLine("[native] cook: disc=%s", discDir.c_str());
    LogLine("[native] cook: out=%s", outDir.c_str());
    LogLine("[native] cook: status=%s", statusPath.c_str());
    LogLine("[native] cook: progress=%s", progressPath.c_str());

    // The script reads the paths from sys.argv; the environment is a second
    // copy for the case where argv somehow arrives incomplete.
    setenv("LUMA_COOK_DISC", discDir.c_str(), 1);
    setenv("LUMA_COOK_OUT", outDir.c_str(), 1);
    setenv("LUMA_COOK_STATUS", statusPath.c_str(), 1);
    setenv("LUMA_COOK_PROGRESS", progressPath.c_str(), 1);
    setenv("LUMA_COOK_LOG", logPath.c_str(), 1);

    if (!Initialize(home, error)) {
        LogLine("[native] cook: the interpreter did not start: %s", error->c_str());
        return false;
    }

    const std::vector<std::string> argv = {"luma", script, discDir, outDir, statusPath, progressPath, logPath};

    // Every Python object below needs the GIL: Py_Initialize leaves it held by
    // the thread that initialised the interpreter, and a second attempt (after
    // a failed conversion) runs on a new worker thread where it is not held.
    PyGILState_STATE gil = PyGILState_Ensure();
    if (!SetArgv(argv, error)) {
        PyGILState_Release(gil);
        return false;
    }
    // The script ends with sys.exit(main()). The driver swallows a clean exit
    // (PyRun_SimpleString would end the whole app) and turns an error into the
    // status file the installer reads.
    std::string why;
    const bool ok = RunScript(kDriver, &why);
    if (!ok) {
        *error = "El conversor se detuvo: " + why;
        LogLine("[native] cook failed: %s", why.c_str());
    } else {
        EnsureStatus(statusPath);
        LogLine("[native] cook script finished");
    }
    PyGILState_Release(gil);
    return ok;
}
