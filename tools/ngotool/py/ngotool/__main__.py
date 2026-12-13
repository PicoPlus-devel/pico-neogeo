"""python3 ngotool.pyz ..., or python3 -m ngotool ..."""
import os
import sys

if sys.version_info < (3, 8):
    sys.exit('ngoTool needs Python 3.8 or later')

from ngotool.cli import main  # noqa: E402

if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
    except BrokenPipeError:
        # the output closed (| head): stop quietly, as a C program does
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        sys.exit(141)
