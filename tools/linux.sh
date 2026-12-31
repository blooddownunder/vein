#!/bin/bash
# Release packages for x86-64. Build the codec and Linux viewer first.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
v=$(cat VERSION)
[[ $v =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
[[ $(build/vein-viewer --version) == "$v" ]]
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
name=vein-$v-linux-x86_64
pkg=$tmp/$name
root=$tmp/root
mkdir -p "$tmp/work/build" "$pkg" "$root"/{DEBIAN,usr/{bin,lib,share/{applications,doc/vein-remote}}}
cp -r --parents libs/{common,server} clients/cli servers/linux third_party tests/paint.h tools/vein_support.py build.sh VERSION "$tmp/work/"
cp build/{libvein_core.a,vein_core.h} "$tmp/work/build/"
# Build on Debian 12, which predates libei. Include the input client in
# vein-server so GNOME can reach the whole screen at fractional scales,
# including on an offline install with no libei package.
curl --fail --silent --show-error --location --retry 3 --proto '=https' \
    https://deb.debian.org/debian/pool/main/libe/libei/libei_1.3.901.orig.tar.bz2 -o "$tmp/libei.tar.bz2"
echo "ecf41a071a38d712da633b579d8afbbf2ca134cbe0ab2162172f79941ae39e81  $tmp/libei.tar.bz2" | sha256sum -c -
mkdir "$tmp/ei"
tar -xjf "$tmp/libei.tar.bz2" --strip-components=1 -C "$tmp/ei"
docker build -t vein-desktop-build -q -f - "$tmp/ei" <<'DOCKER' >/dev/null
FROM debian:bookworm-slim AS input
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends gcc libc6-dev pkg-config meson python3-jinja2 \
    >/dev/null && rm -rf /var/lib/apt/lists/*
COPY . /src/
RUN meson setup /obj /src --buildtype=release --default-library=static \
    -Dtests=disabled -Dlibeis=disabled -Dliboeffis=disabled --prefix=/opt/ei --libdir=lib \
    && meson install -C /obj

FROM debian:bookworm-slim
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    gcc libc6-dev libssl-dev pkg-config libsystemd-dev libpipewire-0.3-dev \
    libwayland-dev libwayland-bin libxkbcommon-dev libsdl2-dev python3 systemd \
    >/dev/null && rm -rf /var/lib/apt/lists/*
COPY --from=input /opt/ei /opt/ei
ENV PKG_CONFIG_PATH=/opt/ei/lib/pkgconfig
RUN pkg-config --exists libei-1.0
DOCKER
docker run --rm --network none -u "$(id -u):$(id -g)" -v "$tmp/work:/w" -w /w vein-desktop-build \
    sh -ec './build.sh linux; ./build.sh cli; test "$(build/vein-server --version)" = "$(cat VERSION)"; test "$(build/vein --version)" = "$(cat VERSION)"'
install -m 755 "$tmp"/work/build/{vein-server,vein,vein-setup} build/vein-viewer "$pkg/"
strip "$pkg"/{vein-server,vein}
install -m 644 tools/vein_support.py LICENSE THIRD-PARTY-NOTICES.md assets/fonts/*-OFL.txt "$pkg/"
install -m 644 servers/linux/README.md "$pkg/SERVER.md"
install -m 644 clients/cli/README.md "$pkg/CLIENT.md"
install -m 644 clients/web/README.md "$pkg/VIEWER.md"
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$tmp" -cf - "$name" |
    gzip -n > "$tmp/$name.tar.gz"
mv "$tmp/$name.tar.gz" build/

cp -r "$pkg" "$root/usr/lib/vein-remote"
for f in vein-setup vein-server vein-viewer vein; do
    link=$f
    [[ $link != vein ]] || link=vein-client
    ln -s "../lib/vein-remote/$f" "$root/usr/bin/$link"
done
install -m 644 servers/linux/package/*.desktop "$root/usr/share/applications/"
cat LICENSE THIRD-PARTY-NOTICES.md assets/fonts/*-OFL.txt > "$root/usr/share/doc/vein-remote/copyright"
sed -e "s/@VERSION@/$v/" -e "s/@SIZE@/$(du -sk "$root/usr" | cut -f1)/" \
    servers/linux/package/control > "$root/DEBIAN/control"
dpkg-deb --root-owner-group -Zxz --build "$root" "build/vein-remote_${v}_amd64.deb"
./tools/deb.sh
function digest() { sha256sum "build/$1" | cut -d ' ' -f1; }
sed -e "s/@VERSION@/$v/" \
    -e "s/@DESKTOP@/$(digest "vein-remote_${v}_amd64.deb")/" \
    -e "s/@VM@/$(digest "vein_${v}_amd64.deb")/" \
    -e "s/@ARCHIVE@/$(digest "$name.tar.gz")/" \
    tools/linux-setup.sh > build/vein-setup.sh
chmod 755 build/vein-setup.sh
bash -n build/vein-setup.sh
build/vein-setup.sh --help
