FROM debian:trixie-slim
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    systemd-sysv libpam-systemd dbus-user-session dbus-daemon sudo \
    iproute2 avahi-daemon avahi-utils python3 sway swaybg grim libgl1-mesa-dri libegl-mesa0 \
    libssl3t64 libsystemd0 libpipewire-0.3-0t64 libsdl2-2.0-0 pipewire-bin \
    libpipewire-0.3-modules nodejs fonts-dejavu-core libnspr4 libnss3 libatk-bridge2.0-0t64 \
    libxcomposite1 libxdamage1 libxfixes3 libxrandr2 libgbm1 libasound2t64 libgtk-3-0t64 \
    libdbus-glib-1-2 xdg-utils desktop-file-utils \
    && apt-get clean && rm -rf /var/lib/apt/lists/*
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    kmod linux-image-amd64 initramfs-tools zstd && apt-get clean && rm -rf /var/lib/apt/lists/* \
    && rm -f /etc/machine-id /var/lib/dbus/machine-id \
    && cp -L /vmlinuz /test-kernel && cp -L /initrd.img /test-initrd \
    && rm -f /boot/vmlinuz-* /boot/initrd.img-*
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends zxing-cpp-tools \
    && apt-get clean && rm -rf /var/lib/apt/lists/* && command -v ZXingReader
ARG VERSION
RUN useradd --create-home --uid 1000 --shell /bin/bash desktop && useradd --create-home --uid 1001 --shell /bin/bash laptop \
    && mkdir -p /var/lib/systemd/linger /opt/test && touch /var/lib/systemd/linger/desktop /etc/vein-test-guest \
    && echo "desktop ALL=(root) NOPASSWD: /usr/bin/apt-get install ./vein-remote_${VERSION}_amd64.deb" > /etc/sudoers.d/test \
    && echo 'APT::Install-Recommends "false";' >/etc/apt/apt.conf.d/98offline \
    && chmod 440 /etc/sudoers.d/test && visudo -c \
    && printf '%s\n' '[Unit]' 'Description=Vein private LAN test' \
        'After=user@1000.service dbus.service avahi-daemon.service' 'Wants=user@1000.service avahi-daemon.service' \
        '[Service]' 'Type=oneshot' 'StandardOutput=journal+console' 'StandardError=journal+console' \
        'ExecStart=/bin/bash /opt/test/guest.sh' 'ExecStopPost=/usr/bin/systemctl --no-block poweroff' \
        'TimeoutStartSec=160s' '[Install]' 'WantedBy=multi-user.target' > /etc/systemd/system/test-desktop.service \
    && systemctl enable test-desktop.service
