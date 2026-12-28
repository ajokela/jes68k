"""Shared by the page tests, which use the installed Chrome through Playwright.

Chrome sometimes starts Google's updater, and Playwright waits for that program when it closes the browser, for minutes.
So a page test never closes the browser: finish() reports the result and ends the process, and Playwright's own helper
process then ends Chrome.
"""
import contextlib
import os
import sys
import traceback

from playwright.sync_api import sync_playwright


def playwright():
    return contextlib.nullcontext(sync_playwright().start())


def finish(main):
    code = 0
    try:
        main()
    except BaseException:
        traceback.print_exc()
        code = 1
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(code)
