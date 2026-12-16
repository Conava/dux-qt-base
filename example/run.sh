#!/usr/bin/env bash
exec python3 -c '
import ctypes, signal, sys

signal.signal(signal.SIGINT, signal.SIG_DFL)
lib = ctypes.CDLL("libdux-qt-runtime.so.0")
args = [arg.encode() for arg in sys.argv[1:]]
argv = (ctypes.c_char_p * (len(args) + 1))(*args, None)
sys.exit(lib.dqr_main(len(args), argv))
' "$0" "$@"
