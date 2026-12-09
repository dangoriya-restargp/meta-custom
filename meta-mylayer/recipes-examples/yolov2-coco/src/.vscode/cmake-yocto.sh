#!/usr/bin/env bash

sdk_setup=/opt/poky/5.0.5/environment-setup-cortexa53-poky-linux

if [[ ! -r "$sdk_setup" ]]; then
    printf 'Di1-SDK environment setup script is missing or unreadable: %s\n' "$sdk_setup" >&2
    exit 1
fi

source "$sdk_setup" || {
    printf 'Failed to load Di1-SDK environment: %s\n' "$sdk_setup" >&2
    exit 1
}

exec cmake "$@"
