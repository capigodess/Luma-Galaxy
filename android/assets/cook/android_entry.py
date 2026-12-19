#!/usr/bin/env python3
"""Cook an extracted disc inside the Android app.

  android_entry.py <extracted disc> <output dir> <status> <progress> <log>

The port's own cooker (cook.py) does the work; this wrapper only adapts it to
the phone: one process (the embedded interpreter cannot spawn workers), and the
installer screen reads two small files instead of stdout:

  <status>    "OK" or "ERROR <text>", written once at the end
  <progress>  "<done> <total>" files, rewritten as the work advances

Everything the cooker prints goes to <log> (opened in append mode: the native
side writes the first lines of the same file). The paths also arrive as
LUMA_COOK_* environment variables, so a short argv cannot lose them.
"""
import os
import sys
import traceback


def main():
    args = sys.argv[1:6]
    if len(args) < 5:
        env = os.environ
        args = [env.get('LUMA_COOK_DISC', ''), env.get('LUMA_COOK_OUT', ''),
                env.get('LUMA_COOK_STATUS', ''), env.get('LUMA_COOK_PROGRESS', ''),
                env.get('LUMA_COOK_LOG', '')]
    disc_dir, out_dir, status_path, progress_path, log_path = (args + [''] * 5)[:5]
    if not (disc_dir and out_dir and status_path and log_path):
        sys.stderr.write('android_entry: missing paths: %r\n' % (sys.argv,))
        return 2

    log = None

    def write_status(text):
        try:
            with open(status_path, 'w', encoding='utf-8') as fh:
                fh.write(text)
        except OSError:
            pass

    def logline(text):
        # A write to a full card must not abort the conversion: the progress
        # file and the status are what the screen reads.
        try:
            log.write(text + '\n')
            log.flush()
        except OSError:
            pass

    try:
        log = open(log_path, 'a', encoding='utf-8', errors='replace')
        sys.stdout = log
        sys.stderr = log
        logline('START ' + sys.version.replace('\n', ' '))
        logline('argv %r' % (sys.argv,))
        logline('cwd ' + os.getcwd())
        logline('disc ' + disc_dir)
        logline('out ' + out_dir)
        # runpy.run_path puts the script *file* on sys.path, not its folder,
        # so the cooker's own modules have to be added here.
        here = os.path.dirname(os.path.abspath(__file__))
        sys.path.insert(0, here)
        sys.path.insert(0, os.path.dirname(here))
        logline('path ' + here)
        # Written before the import: if the process dies inside it, the screen
        # sees an empty status and the log says how far it got.
        write_status('')

        free = None
        try:
            import shutil
            free = shutil.disk_usage(disc_dir).free
            logline('free %d' % free)
            if free < 512 * 1024 * 1024:
                write_status('ERROR queda muy poco espacio libre en el teléfono (%d MB)'
                             % (free // (1024 * 1024)))
                return 1
        except OSError as error:
            logline('free: %s' % error)

        logline('importing cook')
        import cook
        logline('cook imported')

        # The cooked tree is about the size of the extracted one; with very
        # little room the writes fail with "No space left on device" and the
        # conversion aborts halfway. Check before starting, not after.
        extracted = 0
        files_dir = os.path.join(disc_dir, 'files')
        for root, _, names in os.walk(files_dir):
            for name in names:
                try:
                    extracted += os.path.getsize(os.path.join(root, name))
                except OSError:
                    pass
        needed = extracted + (1 << 30)
        free = shutil.disk_usage(disc_dir).free
        logline('extracted %d need %d free %d' % (extracted, needed, free))
        if free < needed:
            write_status('ERROR no hay espacio suficiente para convertir el juego: '
                         'hacen falta unos %d MB y quedan %d MB. Libera espacio y vuelve '
                         'a intentarlo.' % (needed // (1024 * 1024), free // (1024 * 1024)))
            return 1

        def progress(done, total):
            try:
                with open(progress_path, 'w', encoding='utf-8') as fh:
                    fh.write('%d %d' % (done, total))
            except OSError:
                pass
            logline('PROGRESS %d %d' % (done, total))
            if done % 32 == 0:
                try:
                    logline('free %d' % shutil.disk_usage(out_dir).free)
                except OSError:
                    pass

        result = cook.convert(disc_dir, out_dir, jobs=1, with_movies=True,
                              progress=progress, serial=True)
        if result:
            write_status('ERROR %d archivo(s) del disco no se pudieron convertir' % result)
        else:
            write_status('OK')
    except SystemExit as error:
        write_status('ERROR %s' % error)
    except BaseException as error:  # the message goes to the screen; details to the log
        traceback.print_exc()
        write_status('ERROR error inesperado: %s' % error)
    finally:
        try:
            sys.stdout.flush()
            sys.stderr.flush()
        except BaseException:
            pass
        if log is not None:
            try:
                log.close()
            except OSError:
                pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
