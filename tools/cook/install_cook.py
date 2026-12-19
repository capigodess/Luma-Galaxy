#!/usr/bin/env python3
"""Cook an extracted disc for the desktop port, with progress for the installer.

  install_cook.py <extracted DATA dir> <output dir>

The launcher (source/windows/src/win_launcher.cpp) runs this with the bundled
Python and reads its stdout:

  PROGRESS <done> <total>   files converted so far
  COOK_DONE 0               everything converted
  COOK_ERROR <text>         the conversion stopped

Anything else is copied to logs/install.log.
"""
import multiprocessing
import os
import sys
import traceback

if __name__ == '__main__':
    multiprocessing.freeze_support()

    HERE = os.path.dirname(os.path.abspath(__file__))
    sys.path.insert(0, HERE)
    sys.path.insert(0, os.path.dirname(HERE))

    import cook

    if len(sys.argv) < 3:
        print('COOK_ERROR usage: install_cook.py <extracted disc> <output>', flush=True)
        sys.exit(2)

    def progress(done, total):
        print('PROGRESS %d %d' % (done, total), flush=True)

    print('COOK_START', flush=True)
    try:
        result = cook.convert(sys.argv[1], sys.argv[2],
                              jobs=min(os.cpu_count() or 1, 8),
                              with_movies=True,
                              progress=progress)
    except SystemExit as error:
        print('COOK_ERROR %s' % error, flush=True)
        sys.exit(2)
    except BaseException:
        traceback.print_exc()
        print('COOK_ERROR unexpected error', flush=True)
        sys.exit(2)

    if result:
        print('COOK_ERROR %d file(s) could not be converted' % result, flush=True)
        sys.exit(1)
    print('COOK_DONE 0', flush=True)
