#!/bin/sh
exec python3 "$(dirname "$0")/check_no_game_data.py" "$@"
