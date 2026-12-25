#!/bin/bash
# Run the live smoke test in a small virtual machine, for CI. The kernel
# of GitHub's runners is built without sound (CONFIG_SOUND is not set),
# so it has no ALSA sequencer and no module can add one. Ubuntu's generic
# kernel has it. virtme-ng boots that kernel on the machine's own files,
# so the synth, PulseAudio and Python in there are the installed ones.
#
# Needs /dev/kvm, sudo, and apt with an up-to-date package list. It
# installs packages and kernel modules, so it only runs where CI=true.
set -euo pipefail
cd "$(dirname "$0")/.."

if [ "${1:-}" = inside ]; then              # in the machine, as root
    modprobe snd-seq-dummy
    # /run is the machine's own; /root belongs to the host.
    export HOME=/run/smoke XDG_RUNTIME_DIR=/run/smoke TERM=xterm
    mkdir -m 700 "$HOME"
    # No sound card is needed, the test brings its own null sink.
    pulseaudio --daemonize=yes --exit-idle-time=-1 --log-level=error
    STRETTO_REQUIRE_LIVE=1 ./tests/test_smoke_live.sh
    exit
fi

if [ "${CI:-}" != true ]; then
    echo "FAIL: this changes the machine and is for CI; use 'make test-smoke'"
    exit 1
fi

sudo NEEDRESTART_SUSPEND=1 apt-get install -y -qq --no-install-recommends virtme-ng qemu-system-x86 \
    pulseaudio pulseaudio-utils python3-numpy > /dev/null
v=$(apt-cache depends linux-image-generic |
    sed -n 's/.*Depends: linux-image-\([0-9].*\)/\1/p')
# Not installed, which would also set it up for booting, and not unpacked
# into /, which would replace the link /lib by a directory.
k=$(mktemp -d)
(cd "$k" && apt-get download -qq "linux-image-$v" "linux-modules-$v" \
    "linux-modules-extra-$v")
for d in "$k"/*.deb; do sudo dpkg -x "$d" "$k"; done
sudo cp -r "$k/lib/modules/$v" /usr/lib/modules/
sudo depmod "$v"
# In /boot, or virtme-ng does not find the modules that belong to it.
sudo install -m 644 "$k/boot/vmlinuz-$v" /boot/
sudo rm -rf "$k"
sudo chmod a+rw /dev/kvm
echo "=== live smoke test under Linux $v ==="
timeout -k 10 540 vng --run "/boot/vmlinuz-$v" --rw --user root \
    --cpus "$(nproc)" --memory 4G -- bash tests/smoke_in_vm.sh inside < /dev/null
