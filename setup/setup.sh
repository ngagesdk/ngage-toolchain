#!/bin/sh
# Source checkout: download the SDK and build libraries (release packages need nothing).
exec "$(dirname "$0")/../bin/ngage-setup" "$@"
