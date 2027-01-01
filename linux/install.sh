#!/bin/sh
# Installs build/phone-speakers for this user and (re)starts the service.
# At every login: systemctl --user enable phone-speakers
set -eu
cd "$(dirname "$0")/.."
install -Dm755 build/phone-speakers "$HOME/.local/bin/phone-speakers"
install -Dm644 linux/phone-speakers.service "$HOME/.config/systemd/user/phone-speakers.service"
systemctl --user daemon-reload
systemctl --user restart phone-speakers
echo "installed. Next: phone-speakers pair"
